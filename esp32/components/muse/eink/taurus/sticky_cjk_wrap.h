#pragma once
// Lightweight zero-heap CJK + Mixed-ASCII E-Paper Line Wrapper with Kinsoku (標點避頭)
// Fixes premature 4/8-char wrapping, awkward ASCII word-push gaps, and leading-line punctuation.

#include <cstddef>
#include <cstdint>

namespace sticky_text {

struct WrapLineSpan {
  size_t startByte = 0u;
  size_t byteLen = 0u;
};

inline bool isAsciiWordChar(uint32_t cp) {
  return (cp >= '0' && cp <= '9') ||
         (cp >= 'A' && cp <= 'Z') ||
         (cp >= 'a' && cp <= 'z') ||
         cp == '_' || cp == '-' || cp == '.' || cp == '/';
}

inline bool isKinsokuNoStart(uint32_t cp) {
  switch (cp) {
    case 0xFF0C:  // ，
    case 0x3002:  // 。
    case 0x3001:  // 、
    case 0xFF1B:  // ；
    case 0xFF1A:  // ：
    case 0xFF01:  // ！
    case 0xFF1F:  // ？
    case 0xFF09:  // ）
    case 0x300D:  // 」
    case 0x300F:  // 』
    case 0x3009:  // 〉
    case 0x300B:  // 》
    case 0x3011:  // 】
    case 0x201D:  // ”
    case 0x2019:  // ’
    case 0xFF0E:  // ．
    case 0x30FB:  // ・
    case 0x2026:  // …
    case ',':
    case '.':
    case ';':
    case ':':
    case '!':
    case '?':
    case ')':
    case ']':
    case '}':
    case '%':
      return true;
    default:
      return false;
  }
}

inline bool isKinsokuNoEnd(uint32_t cp) {
  switch (cp) {
    case 0xFF08:  // （
    case 0x300C:  // 「
    case 0x300E:  // 『
    case 0x3008:  // 〈
    case 0x300A:  // 《
    case 0x3010:  // 【
    case 0x201C:  // “
    case 0x2018:  // ‘
    case '(':
    case '[':
    case '{':
      return true;
    default:
      return false;
  }
}

inline uint32_t peekUtf8(const char* p, size_t* stepOut) {
  const uint8_t b0 = static_cast<uint8_t>(p[0]);
  if (b0 < 0x80u) {
    *stepOut = 1u;
    return b0;
  }
  if ((b0 & 0xE0u) == 0xC0u && (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u) {
    *stepOut = 2u;
    return ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(p[1]) & 0x3Fu);
  }
  if ((b0 & 0xF0u) == 0xE0u &&
      (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u &&
      (static_cast<uint8_t>(p[2]) & 0xC0u) == 0x80u) {
    *stepOut = 3u;
    return ((b0 & 0x0Fu) << 12) |
           ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
           (static_cast<uint8_t>(p[2]) & 0x3Fu);
  }
  if ((b0 & 0xF8u) == 0xF0u &&
      (static_cast<uint8_t>(p[1]) & 0xC0u) == 0x80u &&
      (static_cast<uint8_t>(p[2]) & 0xC0u) == 0x80u &&
      (static_cast<uint8_t>(p[3]) & 0xC0u) == 0x80u) {
    *stepOut = 4u;
    return ((b0 & 0x07u) << 18) |
           ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 12) |
           ((static_cast<uint8_t>(p[2]) & 0x3Fu) << 6) |
           (static_cast<uint8_t>(p[3]) & 0x3Fu);
  }
  *stepOut = 1u;
  return 0xFFFDu;
}

// Wraps UTF-8 text into `outLines` up to `maxLines`. Returns number of lines produced.
// `widthFn(cp)` returns pixel advance of codepoint `cp`.
template <typename WidthFn>
inline size_t wrapTextLines(const char* text, int maxWidthPx, WidthFn widthFn,
                            WrapLineSpan* outLines, size_t maxLines) {
  if (!text || !outLines || maxLines == 0u || maxWidthPx <= 0) return 0u;

  size_t lineCount = 0u;
  size_t pos = 0u;

  while (text[pos] && lineCount < maxLines) {
    // Emit empty line if explicit newline
    if (text[pos] == '\n') {
      outLines[lineCount++] = WrapLineSpan{pos, 0u};
      ++pos;
      continue;
    }

    const size_t lineStart = pos;
    int curX = 0;
    size_t prevCharStart = pos;
    uint32_t prevCp = 0u;
    int prevCharW = 0;
    size_t lastAsciiWordBreak = pos;
    int asciiWordStartX = 0;
    bool hasAsciiWordBreak = false;

    while (text[pos] && text[pos] != '\n') {
      size_t step = 0u;
      const uint32_t cp = peekUtf8(text + pos, &step);
      if (cp == '\r') {
        pos += step;
        continue;
      }
      const int cw = widthFn(cp);

      if (curX > 0 && curX + cw > maxWidthPx) {
        // 1. Kinsoku (行首避頭): pull previous char down so closing punctuation doesn't start a line
        if (isKinsokuNoStart(cp) && prevCharStart > lineStart && curX - prevCharW > 0) {
          pos = prevCharStart;
          break;
        }
        // 2. Keep ASCII words intact when preceded by space or CJK transition (avoid orphan nearly-empty lines)
        if (isAsciiWordChar(cp) && hasAsciiWordBreak && lastAsciiWordBreak > lineStart &&
            asciiWordStartX * 3 >= maxWidthPx) {
          pos = lastAsciiWordBreak;
          break;
        }
        // 3. Kinsoku (行尾避尾): don't leave an opening bracket/quote stranded at end of line
        if (isKinsokuNoEnd(prevCp) && prevCharStart > lineStart) {
          pos = prevCharStart;
          break;
        }
        break;
      }

      if (cp == ' ') {
        lastAsciiWordBreak = pos + step;
        asciiWordStartX = curX + cw;
        hasAsciiWordBreak = true;
      } else if (isAsciiWordChar(cp)) {
        if (!hasAsciiWordBreak && pos > lineStart && !isAsciiWordChar(prevCp) && !isKinsokuNoEnd(prevCp)) {
          lastAsciiWordBreak = pos;
          asciiWordStartX = curX;
          hasAsciiWordBreak = true;
        }
      } else {
        hasAsciiWordBreak = false;
      }

      prevCharStart = pos;
      prevCp = cp;
      prevCharW = cw;
      curX += cw;
      pos += step;
    }

    size_t lineEnd = pos;
    // Trim trailing single space on auto-wrap (not on explicit \n)
    if (text[pos] && text[pos] != '\n' && lineEnd > lineStart && text[lineEnd - 1u] == ' ') {
      --lineEnd;
    }
    outLines[lineCount++] = WrapLineSpan{lineStart, lineEnd - lineStart};

    if (text[pos] == '\n') {
      ++pos;
    } else {
      // Skip leading spaces on wrapped continuation line
      while (text[pos] == ' ') ++pos;
    }
  }
  return lineCount;
}

}  // namespace sticky_text
