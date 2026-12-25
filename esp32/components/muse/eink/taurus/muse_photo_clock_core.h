#pragma once
// Ported from Taurus Sticky v2.0 R179 (sticky_photo_clock.h & sticky_ota1_frame_remote.h)
// into native Muse Sticky (zero Arduino dependencies).
// Provides 4-Grayscale Photo Clock layout (8px-aligned partial update windows),
// HA remote album caption formatting, and note-tab layout math.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace muse_photo_clock {

static constexpr const char* kPhotoDir = "/sdcard/sticky/clock_photos";
static constexpr const char* kPhotoCfgPath = "/sdcard/sticky/clock_photo_cfg.json";
static constexpr size_t kPhotoBytes = 96000u;  // 48,000 LSB + 48,000 MSB (800x480 4G)

struct PhotoClockConfig {
    uint8_t style = 0;        // 0 = Analog Watch, 1 = Minimal Digital
    uint8_t cxPct = 50;       // 15..85
    uint8_t cyPct = 70;       // 15..85
    uint8_t sizePct = 55;     // 0..100
    bool showAstro = true;
    bool showDate = true;
    bool showLunar = false;
    bool showEnv = true;
    uint8_t rotateMode = 0;   // 0 = Hourly, 1 = Daily, 2 = Manual
    uint16_t photoIdx = 0;
};

struct PhotoLayout {
    uint8_t style = 0;
    int cx = 240;
    int cy = 560;
    int radius = 112;
    int innerR = 94;
    int cardX = 80;
    int cardY = 500;
    int cardW = 320;
    int cardH = 152;
    int digitY = 516;
    bool largeFont = true;
    int winX = 144;
    int winY = 464;
    int winW = 192;
    int winH = 192;
};

inline int align8Down(int v) { return (v < 0) ? 0 : (v & ~7); }
inline int align8Up(int v) { return (v < 0) ? 0 : ((v + 7) & ~7); }

inline PhotoLayout computeLayout(const PhotoClockConfig& cfg, bool land, int cw, int ch) {
    PhotoLayout lo{};
    lo.style = cfg.style;
    const int sizePct = std::max(0, std::min(100, static_cast<int>(cfg.sizePct)));
    const int cxPct = std::max(15, std::min(85, static_cast<int>(cfg.cxPct)));
    const int cyPct = std::max(15, std::min(85, static_cast<int>(cfg.cyPct)));
    const int safeW = std::max(0, cw);
    const int safeH = std::max(0, ch);

    if (cfg.style == 0) {
        const int maxR = land ? 136 : 144;
        const int r = 68 + (sizePct * (maxR - 68)) / 100;
        const int pad = r + 10;
        const int minX = std::min(pad, safeW / 2);
        const int maxX = std::max(minX, safeW - pad);
        const int minY = std::min(pad, safeH / 2);
        const int maxY = std::max(minY, safeH - pad);
        lo.radius = r;
        lo.innerR = std::max(24, r - 18);
        lo.cx = std::max(minX, std::min(maxX, (safeW * cxPct) / 100));
        lo.cy = std::max(minY, std::min(maxY, (safeH * cyPct) / 100));
        const int x0 = align8Down(std::max(0, lo.cx - lo.innerR - 4));
        const int x1 = std::min(align8Up(safeW), align8Up(lo.cx + lo.innerR + 4));
        lo.winX = x0;
        lo.winY = std::max(0, lo.cy - lo.innerR - 4);
        lo.winW = std::max(8, x1 - x0);
        lo.winH = std::max(8, std::min(safeH - lo.winY, (lo.innerR + 4) * 2));
    } else {
        const int cardW = std::min(safeW - 16, 220 + (sizePct * 160) / 100);
        const int cardH = 108 + (sizePct * 64) / 100;
        lo.cardW = std::max(120, cardW);
        lo.cardH = std::max(84, cardH);
        lo.largeFont = (sizePct >= 40);
        lo.cx = std::max(lo.cardW / 2 + 8, std::min(safeW - lo.cardW / 2 - 8, (safeW * cxPct) / 100));
        lo.cy = std::max(lo.cardH / 2 + 8, std::min(safeH - lo.cardH / 2 - 8, (safeH * cyPct) / 100));
        lo.cardX = align8Down(lo.cx - lo.cardW / 2);
        lo.cardY = std::max(0, lo.cy - lo.cardH / 2);
        lo.digitY = lo.cardY + 16;
        lo.winX = lo.cardX;
        lo.winY = lo.cardY;
        lo.winW = std::max(8, align8Up(lo.cardW));
        lo.winH = std::max(8, std::min(safeH - lo.cardY, lo.cardH));
    }
    return lo;
}

inline void formatPortraitAlbumCaption(const char* mainLbl, const char* yearsAgo,
                                       char* out, size_t outSz) {
    if (!out || outSz == 0) return;
    const char* m = mainLbl ? mainLbl : "";
    const char* y = yearsAgo ? yearsAgo : "";
    if (y[0] != '\0' && strcmp(m, y) != 0 && m[0] != '\0') {
        snprintf(out, outSz, "%s · %s", m, y);
    } else {
        snprintf(out, outSz, "%s", m[0] ? m : y);
    }
}

struct NoteTabLayout {
    int tabBtnH;
    int tabHitBot;
    int gridY;
    int rowH;
};

inline NoteTabLayout computeNoteTabLayout(int bodyTop, int bodyH) {
    NoteTabLayout lay{};
    lay.tabBtnH = 32;
    lay.tabHitBot = bodyTop + 36;
    lay.gridY = bodyTop + 38;
    lay.rowH = std::max(52, (bodyH - 130) / 2);
    return lay;
}

}  // namespace muse_photo_clock
