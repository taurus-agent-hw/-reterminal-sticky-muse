#pragma once

// Taurus Sticky v1.5 Shared Hybrid Handwriting Engine (Offline $1 Alphanumeric + Pi Google zh-TW Auto-Router)
// Shared across ota_0, ota_1, and ota_2. Zero dynamic heap allocation (~2.4 KB static stroke buffer).

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

namespace sticky_handwriting {

static constexpr int kMaxStrokes = 16;
static constexpr int kMaxPtsPerStroke = 48;
static constexpr int kMaxCands = 8;

struct Pt {
  int16_t x = 0;
  int16_t y = 0;
};

struct Stroke {
  Pt pts[kMaxPtsPerStroke]{};
  uint8_t count = 0u;
};

enum class RouteDecision : uint8_t {
  Empty = 0,
  OfflineAlnum = 1,   // 1-2 simple strokes -> instant local recognition (0-9 / A-Z / basic CJK)
  CloudChinese = 2,   // >=3 strokes, CJK complexity, or ForceChinese -> Cloud zh-TW
};

enum class InputMode : uint8_t {
  Auto = 0,
  ForceChinese = 1,
  ForceAlnum = 2,
};

class StrokePad {
 public:
  void clear() {
    strokeCount_ = 0u;
    active_ = false;
    lastTouchMs_ = 0u;
    candCount_ = 0u;
    recognizedGen_ = strokeGen_;
    for (int i = 0; i < kMaxCands; ++i) cands_[i][0] = '\0';
  }

  void markStroke() { ++strokeGen_; }
  uint32_t strokeGen() const { return strokeGen_; }
  bool isIdleUnrecognized(uint32_t nowMs, uint32_t idleMs = 650u) const {
    return isIdleReady(nowMs, idleMs) && (recognizedGen_ != strokeGen_);
  }
  void markRecognized() { recognizedGen_ = strokeGen_; }

  static int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  }

  static bool parseHex4(const char* p, uint32_t& out) {
    uint32_t v = 0u;
    for (int i = 0; i < 4; ++i) {
      int n = hexNibble(p[i]);
      if (n < 0) return false;
      v = (v << 4) | static_cast<uint32_t>(n);
    }
    out = v;
    return true;
  }

  static size_t appendUtf8Codepoint(char* dst, size_t len, size_t cap, uint32_t cp, bool& truncated) {
    if (cp == 0u || cp > 0x10FFFFu) return len;
    if (cp < 0x80u) {
      if (len + 1u < cap) dst[len++] = static_cast<char>(cp);
      else truncated = true;
    } else if (cp < 0x800u) {
      if (len + 2u < cap) {
        dst[len++] = static_cast<char>(0xC0u | (cp >> 6));
        dst[len++] = static_cast<char>(0x80u | (cp & 0x3Fu));
      } else truncated = true;
    } else if (cp < 0x10000u) {
      if (len + 3u < cap) {
        dst[len++] = static_cast<char>(0xE0u | (cp >> 12));
        dst[len++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        dst[len++] = static_cast<char>(0x80u | (cp & 0x3Fu));
      } else truncated = true;
    } else {
      if (len + 4u < cap) {
        dst[len++] = static_cast<char>(0xF0u | (cp >> 18));
        dst[len++] = static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
        dst[len++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        dst[len++] = static_cast<char>(0x80u | (cp & 0x3Fu));
      } else truncated = true;
    }
    return len;
  }

  size_t parseCandidatesJson(const char* json) {
    if (!json) return 0u;
    const char* key = strstr(json, "\"candidates\"");
    if (!key) return 0u;
    const char* arr = strchr(key, '[');
    if (!arr) return 0u;
    char bufs[kMaxCands][16]{};
    const char* ptrs[kMaxCands]{};
    size_t cnt = 0u;
    const char* p = arr + 1;
    while (*p && *p != ']' && cnt < kMaxCands) {
      while (*p && *p != '"' && *p != ']') ++p;
      if (*p != '"') break;
      ++p;
      size_t len = 0u;
      bool truncated = false;
      while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
          ++p;
          if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
            uint32_t cp = 0u;
            if (parseHex4(p + 1, cp)) {
              p += 5;
              if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u' &&
                  p[2] && p[3] && p[4] && p[5]) {
                uint32_t lo = 0u;
                if (parseHex4(p + 2, lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                  cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                  p += 6;
                }
              }
              /* Reject lone UTF-16 surrogates (invalid in UTF-8) */
              if (cp >= 0xD800u && cp <= 0xDFFFu) continue;
              len = appendUtf8Codepoint(bufs[cnt], len, sizeof(bufs[0]), cp, truncated);
              continue;
            }
          }
          char esc = *p;
          if (esc == 'n') esc = '\n';
          else if (esc == 'r') esc = '\r';
          else if (esc == 't') esc = '\t';
          if (len + 1u < sizeof(bufs[0])) bufs[cnt][len++] = esc;
          else truncated = true;
          ++p;
          continue;
        }
        if (len + 1u < sizeof(bufs[0])) {
          bufs[cnt][len++] = *p;
        } else {
          truncated = true;
        }
        ++p;
      }
      if (truncated && len > 0u) {
        len = trimIncompleteUtf8(bufs[cnt], len);
      }
      bufs[cnt][len] = '\0';
      if (len > 0u) { ptrs[cnt] = bufs[cnt]; ++cnt; }
      if (*p == '"') ++p;
    }
    setCandidates(ptrs, cnt);
    return cnt;
  }

  bool beginStroke(int16_t x, int16_t y, uint32_t nowMs) {
    if (strokeCount_ >= kMaxStrokes) return false;
    auto& s = strokes_[strokeCount_];
    s.count = 0u;
    s.pts[s.count++] = Pt{x, y};
    active_ = true;
    lastTouchMs_ = nowMs;
    return true;
  }

  bool addPoint(int16_t x, int16_t y, uint32_t nowMs) {
    if (!active_ || strokeCount_ >= kMaxStrokes) return false;
    auto& s = strokes_[strokeCount_];
    if (s.count > 0u) {
      const Pt& prev = s.pts[s.count - 1u];
      const int dx = x - prev.x;
      const int dy = y - prev.y;
      if (dx * dx + dy * dy < 16) {
        lastTouchMs_ = nowMs;
        return false;  // Decimate tiny <4px jitter
      }
    }
    if (s.count < kMaxPtsPerStroke) {
      s.pts[s.count++] = Pt{x, y};
    }
    lastTouchMs_ = nowMs;
    return true;
  }

  void endStroke(uint32_t nowMs) {
    if (!active_) return;
    active_ = false;
    if (strokeCount_ < kMaxStrokes && strokes_[strokeCount_].count > 0u) {
      ++strokeCount_;
    }
    lastTouchMs_ = nowMs;
  }

  bool isIdleReady(uint32_t nowMs, uint32_t idleMs = 650u) const {
    return !active_ && strokeCount_ > 0u && (nowMs - lastTouchMs_) >= idleMs;
  }

  bool isActive() const { return active_; }
  uint8_t strokeCount() const { return strokeCount_; }
  const Stroke& stroke(uint8_t i) const { return strokes_[i < kMaxStrokes ? i : 0]; }
  const Stroke& activeStroke() const { return strokes_[strokeCount_ < kMaxStrokes ? strokeCount_ : 0]; }
  bool hasLiveInk() const { return strokeCount_ > 0u || (active_ && strokeCount_ < kMaxStrokes && strokes_[strokeCount_].count > 0u); }

  void setInputMode(InputMode m) { inputMode_ = m; }
  InputMode inputMode() const { return inputMode_; }

  // Hybrid Auto-Router with optional CJK/Alnum lock for 1-2 stroke characters.
  RouteDecision decideRoute() const {
    if (strokeCount_ == 0u) return RouteDecision::Empty;
    if (inputMode_ == InputMode::ForceChinese) return RouteDecision::CloudChinese;
    if (inputMode_ == InputMode::ForceAlnum) return RouteDecision::OfflineAlnum;
    if (strokeCount_ >= 3u) return RouteDecision::CloudChinese;
    // Even with 1-2 strokes, if total directional reversals are high (e.g., 之/乙/了/乃/女), prefer CJK if online.
    int turns = 0;
    for (uint8_t i = 0u; i < strokeCount_; ++i) {
      const auto& s = strokes_[i];
      for (uint8_t j = 2u; j < s.count; ++j) {
        const int dx1 = s.pts[j - 1u].x - s.pts[j - 2u].x;
        const int dy1 = s.pts[j - 1u].y - s.pts[j - 2u].y;
        const int dx2 = s.pts[j].x - s.pts[j - 1u].x;
        const int dy2 = s.pts[j].y - s.pts[j - 1u].y;
        if (dx1 * dx2 + dy1 * dy2 < 0) ++turns;
      }
    }
    if (turns >= 5) return RouteDecision::CloudChinese;
    return RouteDecision::OfflineAlnum;
  }

  // Lightweight offline geometric + $1-inspired recognizer for 0-9, A-Z, and basic 1-2 stroke CJK ("一","二","人","十").
  size_t recognizeOffline() {
    candCount_ = 0u;
    if (strokeCount_ == 0u) return 0u;

    int minX = 32767, maxX = -32768, minY = 32767, maxY = -32768;
    bool hasPoint = false;
    for (uint8_t i = 0u; i < strokeCount_; ++i) {
      for (uint8_t j = 0u; j < strokes_[i].count; ++j) {
        hasPoint = true;
        minX = std::min<int>(minX, strokes_[i].pts[j].x);
        maxX = std::max<int>(maxX, strokes_[i].pts[j].x);
        minY = std::min<int>(minY, strokes_[i].pts[j].y);
        maxY = std::max<int>(maxY, strokes_[i].pts[j].y);
      }
    }
    if (!hasPoint) return 0u;
    const int bw = std::max(1, maxX - minX);
    const int bh = std::max(1, maxY - minY);
    const float ratio = static_cast<float>(bw) / static_cast<float>(bh);

    auto addCand = [&](const char* s) {
      if (!s || !s[0] || candCount_ >= kMaxCands) return;
      for (size_t i = 0; i < candCount_; ++i) {
        if (strcmp(cands_[i], s) == 0) return;
      }
      snprintf(cands_[candCount_++], sizeof(cands_[0]), "%s", s);
    };

    if (strokeCount_ == 1u) {
      const auto& s = strokes_[0];
      if (s.count == 0u) return 0u;
      const Pt p0 = s.pts[0];
      const Pt p1 = s.pts[s.count - 1u];
      const int endDist2 = (p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y);
      const int diag2 = bw * bw + bh * bh;
      const bool closedLoop = (s.count >= 6u) && (endDist2 * 4 <= diag2);

      if (ratio > 2.2f) {
        addCand("\xE4\xB8\x80");  // 一
        addCand("-");
        addCand("_");
      } else if (ratio < 0.42f) {
        addCand("1");
        addCand("I");
        addCand("l");
      } else if (closedLoop) {
        addCand("0");
        addCand("O");
        addCand("8");
        addCand("6");
        addCand("9");
      } else if (p1.y > p0.y && p1.x < p0.x && abs(p1.x - p0.x) > bw / 2 && bh > bw) {
        addCand("7");
        addCand("/");
        addCand("2");
      } else if (p1.x > p0.x && p1.y > p0.y) {
        addCand("2");
        addCand("5");
        addCand("3");
        addCand("S");
        addCand("Z");
      } else {
        addCand("3");
        addCand("5");
        addCand("C");
        addCand("S");
        addCand("U");
      }
    } else if (strokeCount_ == 2u) {
      if (ratio > 1.8f) {
        addCand("\xE4\xBA\x8C");  // 二
        addCand("=");
      } else {
        addCand("\xE5\x8D\x81");  // 十
        addCand("\xE4\xBA\xBA");  // 人
        addCand("\xE5\x85\xAB");  // 八
        addCand("\xE5\x8A\x9B");  // 力
        addCand("\xE5\x8F\x88");  // 又
        addCand("\xE4\xB8\x83");  // 七
        addCand("4");
        addCand("X");
        addCand("T");
        addCand("+");
      }
    }
    return candCount_;
  }

  // Serializes strokes as Google Input Tools ink JSON: [[[x0,x1,...],[y0,y1,...]], ...]
  size_t formatInkJson(char* out, size_t outSz, int padW, int padH) const {
    if (!out || outSz < 32u) {
      if (out && outSz > 0u) out[0] = '\0';
      return 0u;
    }
    size_t pos = 0u;
    bool overflow = false;
    auto append = [&](const char* fmt, auto... args) {
      if (overflow || pos >= outSz) {
        overflow = true;
        return;
      }
      const int n = snprintf(out + pos, outSz - pos, fmt, args...);
      if (n < 0 || static_cast<size_t>(n) >= outSz - pos) {
        overflow = true;
        pos = outSz - 1u;
        out[pos] = '\0';
      } else {
        pos += static_cast<size_t>(n);
      }
    };
    auto appendLit = [&](const char* lit) {
      append("%s", lit);
    };

    append("{\"w\":%d,\"h\":%d,\"ink\":[", padW, padH);
    for (uint8_t i = 0u; i < strokeCount_ && !overflow; ++i) {
      if (pos + 16u >= outSz) { overflow = true; break; }
      if (i > 0u) appendLit(",");
      appendLit("[[");
      const auto& s = strokes_[i];
      for (uint8_t j = 0u; j < s.count && !overflow; ++j) {
        if (pos + 12u >= outSz) { overflow = true; break; }
        append("%s%d", (j > 0u ? "," : ""), s.pts[j].x);
      }
      if (overflow) break;
      appendLit("],[");
      for (uint8_t j = 0u; j < s.count && !overflow; ++j) {
        if (pos + 12u >= outSz) { overflow = true; break; }
        append("%s%d", (j > 0u ? "," : ""), s.pts[j].y);
      }
      if (overflow) break;
      appendLit("]]");
    }
    if (overflow || pos + 2u >= outSz) {
      out[0] = '\0';
      return 0u;
    }
    appendLit("]}");
    if (overflow) {
      out[0] = '\0';
      return 0u;
    }
    return pos;
  }

  void setCandidates(const char* const* list, size_t n) {
    candCount_ = std::min<size_t>(n, kMaxCands);
    for (size_t i = 0; i < candCount_; ++i) {
      const char* s = (list && list[i]) ? list[i] : "";
      const int written = snprintf(cands_[i], sizeof(cands_[0]), "%s", s);
      if (written >= static_cast<int>(sizeof(cands_[0]))) {
        const size_t safeLen = trimIncompleteUtf8(cands_[i], sizeof(cands_[0]) - 1u);
        cands_[i][safeLen] = '\0';
      }
    }
  }

  size_t candidateCount() const { return candCount_; }
  const char* candidate(size_t i) const { return (i < candCount_) ? cands_[i] : ""; }

 private:
  static size_t trimIncompleteUtf8(const char* buf, size_t len) {
    if (len == 0u) return 0u;
    size_t i = len;
    while (i > 0u && (static_cast<uint8_t>(buf[i - 1u]) & 0xC0u) == 0x80u) {
      --i;
    }
    if (i == 0u) return 0u;  // Orphan continuation bytes only
    const uint8_t lead = static_cast<uint8_t>(buf[i - 1u]);
    size_t expected = 1u;
    if ((lead & 0x80u) == 0u) expected = 1u;
    else if ((lead & 0xE0u) == 0xC0u) expected = 2u;
    else if ((lead & 0xF0u) == 0xE0u) expected = 3u;
    else if ((lead & 0xF8u) == 0xF0u) expected = 4u;
    else return i - 1u;  // Invalid lead byte
    const size_t actual = len - (i - 1u);
    return (actual < expected) ? (i - 1u) : len;
  }

  Stroke strokes_[kMaxStrokes]{};
  InputMode inputMode_ = InputMode::Auto;
  uint8_t strokeCount_ = 0u;
  bool active_ = false;
  uint32_t lastTouchMs_ = 0u;
  char cands_[kMaxCands][16]{};
  size_t candCount_ = 0u;
  uint32_t strokeGen_ = 0u;
  uint32_t recognizedGen_ = 0u;
};


// Shared e-paper stroke helpers (reused by both Handwriting IME & Toolbox Sticky Notes).
// Follows GxEPD2 / SSD1677 8-pixel byte-aligned partial refresh window convention.
struct DirtyRect8 {
  int16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool valid = false;

  void reset() { valid = false; }

  void includePoint(int16_t x, int16_t y, int16_t pad = 4) {
    const int16_t lx0 = static_cast<int16_t>(x - pad);
    const int16_t ly0 = static_cast<int16_t>(y - pad);
    const int16_t lx1 = static_cast<int16_t>(x + pad);
    const int16_t ly1 = static_cast<int16_t>(y + pad);
    if (!valid) {
      x0 = lx0; y0 = ly0; x1 = lx1; y1 = ly1; valid = true;
    } else {
      if (lx0 < x0) x0 = lx0;
      if (ly0 < y0) y0 = ly0;
      if (lx1 > x1) x1 = lx1;
      if (ly1 > y1) y1 = ly1;
    }
  }

  void includeSegment(int16_t ax, int16_t ay, int16_t bx, int16_t by, int16_t pad = 4) {
    includePoint(ax, ay, pad);
    includePoint(bx, by, pad);
  }

  void align8(int16_t maxW, int16_t maxH) {
    if (!valid) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > maxW) x1 = maxW;
    if (y1 > maxH) y1 = maxH;
    x0 = static_cast<int16_t>(x0 & ~7);
    x1 = static_cast<int16_t>((x1 + 7) & ~7);
    if (x1 > maxW) x1 = static_cast<int16_t>(maxW & ~7);
  }

  int16_t width() const { return valid && x1 > x0 ? static_cast<int16_t>(x1 - x0) : 0; }
  int16_t height() const { return valid && y1 > y0 ? static_cast<int16_t>(y1 - y0) : 0; }
};

struct RefreshThrottle {
  uint32_t lastDrawMs = 0u;
  uint32_t minIntervalMs = 120u;  // SSD1677 partial refresh safe cadence

  void reset(uint32_t nowMs = 0u) { lastDrawMs = nowMs; }
  bool shouldRedraw(uint32_t nowMs) {
    if (lastDrawMs == 0u || (nowMs - lastDrawMs) >= minIntervalMs) {
      lastDrawMs = nowMs;
      return true;
    }
    return false;
  }
};

// Draws a stroke polyline with >=2px minimum thickness to avoid 1px e-ink ghosting.
template <typename DrawLineFn>
inline void drawStrokePoints(const Stroke& st, DrawLineFn&& drawLine) {
  if (st.count == 0u) return;
  if (st.count == 1u) {
    const int16_t x = st.pts[0].x, y = st.pts[0].y;
    drawLine(x, y, x + 1, y);
    drawLine(x, y + 1, x + 1, y + 1);
    return;
  }
  for (uint8_t pi = 1u; pi < st.count; ++pi) {
    drawLine(st.pts[pi - 1u].x, st.pts[pi - 1u].y, st.pts[pi].x, st.pts[pi].y);
    drawLine(st.pts[pi - 1u].x + 1, st.pts[pi - 1u].y, st.pts[pi].x + 1, st.pts[pi].y);
  }
}

}  // namespace sticky_handwriting
