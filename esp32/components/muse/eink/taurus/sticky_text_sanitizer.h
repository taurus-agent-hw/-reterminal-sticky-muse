#pragma once
// Lightweight zero-heap UTF-8 Emoji & Unicode Sanitizer for E-Paper UI (Calendar & AI Chat)
// Prevents missing-glyph tofu boxes (□) when rendering arbitrary LLM or calendar strings.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sticky_text {

struct EmojiMapEntry {
  uint32_t cp;
  const char* replacement;
};

// High-frequency semantic Emojis mapped to clean ASCII / zh-TW tags safe for CJK E-Paper fonts
static constexpr EmojiMapEntry kDefaultEmojiMap[] = {
    {0x2705u, "[OK]"},   // ✅
    {0x2714u, "[OK]"},   // ✔
    {0x274Cu, "[X]"},    // ❌
    {0x26A0u, "[!]"},    // ⚠
    {0x2757u, "[!]"},    // ❗
    {0x2753u, "[?]"},    // ❓
    {0x2600u, "[晴]"},   // ☀
    {0x2601u, "[雲]"},   // ☁
    {0x2614u, "[雨]"},   // ☔
    {0x26A1u, "[電]"},   // ⚡
    {0x2B50u, "*"},      // ⭐
    {0x2728u, "*"},      // ✨
    {0x23F0u, "[鬧]"},   // ⏰
    {0x23F3u, "[時]"},   // ⏳
    {0x1F4C5u, "[日]"},  // 📅
    {0x1F4C6u, "[日]"},  // 📆
    {0x1F4CDu, "[地]"},  // 📍
    {0x1F4DDu, "[記]"},  // 📝
    {0x1F4A1u, "[示]"},  // 💡
    {0x1F525u, "[熱]"},  // 🔥
    {0x1F324u, "[晴]"},  // 🌤
    {0x1F327u, "[雨]"},  // 🌧
    {0x1F50Bu, "[電]"},  // 🔋
    {0x1F514u, "[鈴]"},  // 🔔
    {0x1F4CCu, "[釘]"},  // 📌
    {0x1F389u, "[賀]"},  // 🎉
    {0x1F4DEu, "[話]"},  // 📞
    {0x2708u, "[飛]"},   // ✈
    {0x2699u, "[設]"},   // ⚙
    {0x2611u, "[OK]"},   // ☑
};

inline uint32_t decodeUtf8(const char*& p) {
  const uint8_t b0 = static_cast<uint8_t>(*p);
  if (b0 < 0x80u) {
    ++p;
    return b0;
  }
  if ((b0 & 0xE0u) == 0xC0u && (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u) {
    uint32_t cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(p[1]) & 0x3Fu);
    if (cp >= 0x80u) {
      p += 2;
      return cp;
    }
  } else if ((b0 & 0xF0u) == 0xE0u &&
             (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u &&
             (static_cast<uint8_t>(p[2]) & 0xC0u) == 0x80u) {
    uint32_t cp = ((b0 & 0x0Fu) << 12) |
                  ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                  (static_cast<uint8_t>(p[2]) & 0x3Fu);
    if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
      p += 3;
      return cp;
    }
  } else if ((b0 & 0xF8u) == 0xF0u &&
             (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u &&
             (static_cast<uint8_t>(p[2]) & 0xC0u) == 0x80u &&
             (static_cast<uint8_t>(p[3]) & 0xC0u) == 0x80u) {
    uint32_t cp = ((b0 & 0x07u) << 18) |
                  ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 12) |
                  ((static_cast<uint8_t>(p[2]) & 0x3Fu) << 6) |
                  (static_cast<uint8_t>(p[3]) & 0x3Fu);
    if (cp >= 0x10000u && cp <= 0x10FFFFu) {
      p += 4;
      return cp;
    }
  }
  ++p;
  return 0xFFFDu;
}

inline size_t encodeUtf8(uint32_t cp, char* out, size_t rem) {
  if (cp < 0x80u) {
    if (rem < 1u) return 0u;
    out[0] = static_cast<char>(cp);
    return 1u;
  }
  if (cp < 0x800u) {
    if (rem < 2u) return 0u;
    out[0] = static_cast<char>(0xC0u | (cp >> 6));
    out[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
    return 2u;
  }
  if (cp < 0x10000u) {
    if (rem < 3u) return 0u;
    out[0] = static_cast<char>(0xE0u | (cp >> 12));
    out[1] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
    return 3u;
  }
  if (rem < 4u) return 0u;
  out[0] = static_cast<char>(0xF0u | (cp >> 18));
  out[1] = static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
  out[2] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
  out[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
  return 4u;
}

inline const char* lookupEmojiReplacement(uint32_t cp) {
  for (const auto& entry : kDefaultEmojiMap) {
    if (entry.cp == cp) return entry.replacement;
  }
  return nullptr;
}

// Sanitizes UTF-8 text into `dst` (always NUL-terminated if dstCap > 0).
// Returns number of bytes written (excluding NUL).
inline size_t sanitizeForEpd(const char* src, char* dst, size_t dstCap, bool keepPuaIcons = false) {
  if (!dst || dstCap == 0u) return 0u;
  if (!src) {
    dst[0] = '\0';
    return 0u;
  }
  size_t outLen = 0u;
  const char* p = src;
  while (*p && outLen + 1u < dstCap) {
    const uint32_t cp = decodeUtf8(p);
    // Strip variation selectors, ZWJ/ZWNJ/BOM, skin-tone modifiers, and replacement chars
    if (cp == 0xFE0Eu || cp == 0xFE0Fu || cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du ||
        cp == 0x20E3u || cp == 0xFEFFu || (cp >= 0x1F3FBu && cp <= 0x1F3FFu) || cp == 0xFFFDu) {
      continue;
    }
    if (const char* rep = lookupEmojiReplacement(cp)) {
      const size_t rlen = std::strlen(rep);
      if (outLen + rlen >= dstCap) break;
      std::memcpy(dst + outLen, rep, rlen);
      outLen += rlen;
      continue;
    }
    // Drop unmapped SMP Emojis / Pictographs (U+1F000..U+1FAFF), Misc Symbols (U+2600..U+26FF), & Dingbats (U+2700..U+27BF)
    if ((cp >= 0x1F000u && cp <= 0x1FAFFu) || (cp >= 0x2600u && cp <= 0x26FFu) || (cp >= 0x2700u && cp <= 0x27BFu)) {
      continue;
    }
    // Optionally strip PUA icons (U+E000..U+F8FF) when rendering into pure CJK text labels
    if (!keepPuaIcons && cp >= 0xE000u && cp <= 0xF8FFu) {
      continue;
    }
    const size_t w = encodeUtf8(cp, dst + outLen, dstCap - 1u - outLen);
    if (w == 0u) break;
    outLen += w;
  }
  dst[outLen] = '\0';
  return outLen;
}

}  // namespace sticky_text
