#pragma once

// Taurus Sticky v1.5 Cross-System Portrait/Landscape Adaptive Traditional Chinese Keyboard
// Shared across ota_0 (BLE/USB Board), ota_1 (ESPHome Voice/HA), and ota_2 (CrossPlay).
//
// Features:
//  - IMU-driven automatic Landscape (800x480) / Portrait (480x800) layout switching
//  - Gboard-style 3-layer switching: Zhuyin (注音) / English (QWERTY) / Symbols (符號與數字)
//  - Landscape (800x480): 3-line edit area + 8-slot candidate bar + 5-row full keyboard
//      * 11-col Daqian Zhuyin (70x56px), 10-col English QWERTY (76x56px), Numbers & Full/Half Symbols
//  - Portrait (480x800): top 420px edit area + 6-slot candidate bar + one-handed keyboard
//      * Default 4x4 grouped big-key Zhuyin (114x64px), toggleable to 11-col full Zhuyin
//      * English QWERTY (46x60px), 3x4 Numeric Numpad (150x60px)
//  - Zero static keyboard redraw during typing: only dirty-rect refreshes active input line + candidate bar
//  - 8ms short haptic/beep feedback hook on keypress
//  - PSRAM-resident Daqian Zhuyin dictionary loaded from L2 Flash storage @ 0xEA0000 (256 KB)
//    with compact built-in fallback when L2 storage is uninitialized.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sticky_flash_assets.h"
#include "sticky_perf_engine.h"
#include "sticky_handwriting.h"
#include "sticky_ui_theme.h"
#include "taurus_phrase_dict.h"
#include "taurus_viterbi_ime.h"

namespace sticky_keyboard {

// ===== 1. Shared PSRAM Daqian Zhuyin Dictionary ("SZHY" v1 binary) =====
class ZhuyinDict {
 public:
  static constexpr uint32_t kMagic = 0x59485A53u;  // "SZHY" little-endian
  static constexpr uint16_t kVersion = 1u;
  static constexpr size_t kHeaderBytes = 24u;
  static constexpr size_t kIndexEntryBytes = 12u;
  static constexpr size_t kMaxDictBytes = sticky_flash_assets::kZhuyinDictSize;  // 256 KB

  struct BuiltinEntry {
    const char* key;
    const char* cands;  // space-separated UTF-8 candidates
  };

  ~ZhuyinDict() { unload(); }

  static uint8_t* allocPsram(size_t bytes) {
    uint8_t* p = nullptr;
#if STICKY_HAS_ESP_HEAP
    p = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!p) p = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
#else
    p = static_cast<uint8_t*>(malloc(bytes));
#endif
    return p;
  }

  static void freePsram(void* p) {
    if (!p) return;
#if STICKY_HAS_ESP_HEAP
    heap_caps_free(p);
#else
    free(p);
#endif
  }

  static bool validateHeader(const uint8_t* data, size_t len, uint32_t& entryCount,
                             uint32_t& charCount, uint32_t& payloadBytes) {
    if (!data || len < kHeaderBytes || len > kMaxDictBytes) return false;
    uint32_t magic = 0u;
    uint16_t ver = 0u;
    memcpy(&magic, data + 0, 4);
    memcpy(&ver, data + 4, 2);
    memcpy(&entryCount, data + 8, 4);
    memcpy(&charCount, data + 12, 4);
    memcpy(&payloadBytes, data + 16, 4);
    if (magic != kMagic || ver != kVersion) return false;
    if (static_cast<uint64_t>(kHeaderBytes) + static_cast<uint64_t>(payloadBytes) > static_cast<uint64_t>(len)) {
      return false;
    }
    if (static_cast<uint64_t>(entryCount) * static_cast<uint64_t>(kIndexEntryBytes) >
        static_cast<uint64_t>(payloadBytes)) {
      return false;
    }
    return true;
  }

  bool attachOwnedBuffer(uint8_t* mem, size_t len) {
    uint32_t entryCount = 0u, charCount = 0u, payloadBytes = 0u;
    if (!validateHeader(mem, len, entryCount, charCount, payloadBytes)) {
      freePsram(mem);
      return false;
    }
    unload();
    buf_ = mem;
    bufLen_ = len;
    entryCount_ = entryCount;
    charCount_ = charCount;
    payloadBytes_ = payloadBytes;
    return true;
  }

  bool loadFromBuffer(const uint8_t* data, size_t len) {
    unload();
    uint32_t entryCount = 0u, charCount = 0u, payloadBytes = 0u;
    if (!validateHeader(data, len, entryCount, charCount, payloadBytes)) return false;

    uint8_t* mem = allocPsram(len);
    if (!mem) return false;
    memcpy(mem, data, len);
    buf_ = mem;
    bufLen_ = len;
    entryCount_ = entryCount;
    charCount_ = charCount;
    payloadBytes_ = payloadBytes;
    return true;
  }

  bool loadFromL2Flash() {
    uint8_t hdr[kHeaderBytes]{};
    if (!sticky_flash_assets::readZhuyinDict(hdr, sizeof(hdr))) return false;
    uint32_t magic = 0u;
    uint16_t ver = 0u;
    uint32_t payloadBytes = 0u;
    memcpy(&magic, hdr + 0, 4);
    memcpy(&ver, hdr + 4, 2);
    memcpy(&payloadBytes, hdr + 16, 4);
    if (magic != kMagic || ver != kVersion ||
        static_cast<uint64_t>(kHeaderBytes) + static_cast<uint64_t>(payloadBytes) > kMaxDictBytes) {
      return false;
    }
    const size_t total = kHeaderBytes + static_cast<size_t>(payloadBytes);

    uint8_t* mem = allocPsram(total);
    if (!mem) return false;
    if (!sticky_flash_assets::readZhuyinDict(mem, total)) {
      freePsram(mem);
      return false;
    }
    return attachOwnedBuffer(mem, total);
  }

  using FallbackReadFn = bool (*)(uint8_t* dst, size_t maxBytes, size_t* outLen);

  // Tries L2 Flash (0xEA0000) first; if absent, invokes optional SD fallback reader
  // (e.g. /sticky/sticky_zhuyin_dict.bin) and mirrors valid dictionary back to L2 Flash.
  bool loadWithFallback(FallbackReadFn sdReadFn, bool cacheToL2 = true) {
    if (loadFromL2Flash()) return true;
    if (!sdReadFn) return false;
    uint8_t* mem = allocPsram(kMaxDictBytes);
    if (!mem) return false;
    size_t got = 0u;
    if (sdReadFn(mem, kMaxDictBytes, &got) && got >= kHeaderBytes && got <= kMaxDictBytes) {
      if (attachOwnedBuffer(mem, got)) {
        if (cacheToL2) {
          (void)sticky_flash_assets::writeZhuyinDict(buf_, got);
        }
        return true;
      }
      return false;
    }
    freePsram(mem);
    return false;
  }

  void unload() {
    if (buf_) {
      freePsram(buf_);
      buf_ = nullptr;
    }
    bufLen_ = 0u;
    entryCount_ = 0u;
    charCount_ = 0u;
    payloadBytes_ = 0u;
  }

  bool isLoadedFromBinary() const { return buf_ != nullptr && entryCount_ > 0u; }
  uint32_t entryCount() const { return entryCount_; }
  uint32_t charCount() const { return charCount_; }

  // Looks up up to maxOut UTF-8 candidate strings for a Daqian key sequence (e.g. "su3" -> "你", "妳", "擬").
  size_t lookup(const char* daqianKey, const char** outCands, size_t maxOut) const {
    if (!daqianKey || !daqianKey[0] || !outCands || maxOut == 0u) return 0u;
    if (isLoadedFromBinary()) {
      const size_t n = lookupBinary(daqianKey, outCands, maxOut);
      if (n > 0u) return n;
    }
    return lookupBuiltin(daqianKey, outCands, maxOut);
  }

  // Mobile-style prefix lookup: pressing 1st or 1st+2nd Zhuyin keys immediately surfaces matching words/phrases.
  size_t prefixLookup(const char* prefix, const char** outCands, size_t maxOut) const {
    if (!prefix || !prefix[0] || !outCands || maxOut == 0u) return 0u;
    if (isLoadedFromBinary()) {
      const size_t n = prefixLookupBinary(prefix, outCands, maxOut);
      if (n > 0u) return n;
    }
    return prefixLookupBuiltin(prefix, outCands, maxOut);
  }

  // Maps a single Daqian ASCII key to its UTF-8 Zhuyin symbol (41 total: 37 symbols + 4 tones).
  static const char* daqianKeyToSymbol(char k) {
    switch (k) {
      case '1': return "\xE3\x84\x85";  // ㄅ
      case 'q': return "\xE3\x84\x86";  // ㄆ
      case 'a': return "\xE3\x84\x87";  // ㄇ
      case 'z': return "\xE3\x84\x88";  // ㄈ
      case '2': return "\xE3\x84\x89";  // ㄉ
      case 'w': return "\xE3\x84\x8A";  // ㄊ
      case 's': return "\xE3\x84\x8B";  // ㄋ
      case 'x': return "\xE3\x84\x8C";  // ㄌ
      case 'e': return "\xE3\x84\x8D";  // ㄍ
      case 'd': return "\xE3\x84\x8E";  // ㄎ
      case 'c': return "\xE3\x84\x8F";  // ㄏ
      case 'r': return "\xE3\x84\x90";  // ㄐ
      case 'f': return "\xE3\x84\x91";  // ㄑ
      case 'v': return "\xE3\x84\x92";  // ㄒ
      case '5': return "\xE3\x84\x93";  // ㄓ
      case 't': return "\xE3\x84\x94";  // ㄔ
      case 'g': return "\xE3\x84\x95";  // ㄕ
      case 'b': return "\xE3\x84\x96";  // ㄖ
      case 'y': return "\xE3\x84\x97";  // ㄗ
      case 'h': return "\xE3\x84\x98";  // ㄘ
      case 'n': return "\xE3\x84\x99";  // ㄙ
      case 'u': return "\xE3\x84\xA7";  // ㄧ
      case 'j': return "\xE3\x84\xA8";  // ㄨ
      case 'm': return "\xE3\x84\xA9";  // ㄩ
      case '8': return "\xE3\x84\x9A";  // ㄚ
      case 'i': return "\xE3\x84\x9B";  // ㄛ
      case 'k': return "\xE3\x84\x9C";  // ㄜ
      case ',': return "\xE3\x84\x9D";  // ㄝ
      case '9': return "\xE3\x84\x9E";  // ㄞ
      case 'o': return "\xE3\x84\x9F";  // ㄟ
      case 'l': return "\xE3\x84\xA0";  // ㄠ
      case '.': return "\xE3\x84\xA1";  // ㄡ
      case '0': return "\xE3\x84\xA2";  // ㄢ
      case 'p': return "\xE3\x84\xA3";  // ㄣ
      case ';': return "\xE3\x84\xA4";  // ㄤ
      case '/': return "\xE3\x84\xA5";  // ㄥ
      case '-': return "\xE3\x84\xA6";  // ㄦ
      case '7': return "\xCB\x99";      // ˙
      case '6': return "\xCB\x8A";      // ˊ
      case '3': return "\xCB\x87";      // ˇ
      case '4': return "\xCB\x8B";      // ˋ
      default: return nullptr;
    }
  }

 private:
  size_t lookupBinary(const char* key, const char** outCands, size_t maxOut) const {
    if (!key || strlen(key) > 6u) return 0u;
    const uint8_t* idxBase = buf_ + kHeaderBytes;
    const size_t idxBytes = static_cast<size_t>(entryCount_) * kIndexEntryBytes;
    if (payloadBytes_ < idxBytes) return 0u;
    const uint8_t* poolBase = idxBase + idxBytes;
    const size_t poolMax = payloadBytes_ - idxBytes;

    char norm[7]{};
    for (size_t i = 0; i < 6 && key[i] != '\0'; ++i) {
      norm[i] = (key[i] >= 'A' && key[i] <= 'Z') ? static_cast<char>(key[i] + 32) : key[i];
    }

    uint32_t lo = 0u;
    uint32_t hi = entryCount_;
    while (lo < hi) {
      const uint32_t mid = lo + (hi - lo) / 2u;
      const uint8_t* rec = idxBase + static_cast<size_t>(mid) * kIndexEntryBytes;
      const int cmp = memcmp(rec, norm, 6);
      if (cmp == 0) {
        uint32_t off = 0u;
        uint16_t ln = 0u;
        memcpy(&off, rec + 6, 4);
        memcpy(&ln, rec + 10, 2);
        if (static_cast<uint64_t>(off) + static_cast<uint64_t>(ln) > static_cast<uint64_t>(poolMax)) return 0u;
        size_t found = 0u;
        const char* p = reinterpret_cast<const char*>(poolBase + off);
        const char* end = p + ln;
        while (p < end && found < maxOut) {
          const void* nul = memchr(p, '\0', static_cast<size_t>(end - p));
          if (!nul) break;
          if (*p != '\0') {
            outCands[found++] = p;
          }
          p = static_cast<const char*>(nul) + 1;
        }
        return found;
      }
      if (cmp < 0) lo = mid + 1u;
      else hi = mid;
    }
    return 0u;
  }

  static size_t lookupBuiltin(const char* key, const char** outCands, size_t maxOut) {
    // Minimal built-in fallback so typing works even before L2 Flash dictionary is provisioned
    static constexpr const char* kFallbackNi[] = {"\xE4\xBD\xA0", "\xE5\xA6\xB3", "\xE6\x93\xAC"};       // 你 妳 擬
    static constexpr const char* kFallbackHao[] = {"\xE5\xA5\xBD"};                                       // 好
    static constexpr const char* kFallbackWo[] = {"\xE6\x88\x91"};                                        // 我
    static constexpr const char* kFallbackDe[] = {"\xE7\x9A\x84", "\xE5\xBE\x97"};                        // 的 得
    static constexpr const char* kFallbackShi[] = {"\xE6\x98\xAF", "\xE4\xBA\x8B", "\xE5\xB8\x82"};       // 是 事 市
    static constexpr const char* kFallbackBu[] = {"\xE4\xB8\x8D", "\xE6\xAD\xA5", "\xE9\x83\xA8"};        // 不 步 部
    static constexpr const char* kFallbackNiHao[] = {"\xE4\xBD\xA0\xE5\xA5\xBD"};                         // 你好
    static constexpr const char* kFallbackCan[7] = {"餐", "參", "殘", "慘", "燦", "慚", "蠶"};
    static constexpr const char* kFallbackCan3[1] = {"慘"};
    static constexpr const char* kFallbackCan4[3] = {"燦", "懺", "粲"};
    static constexpr const char* kFallbackCan6[3] = {"殘", "慚", "蠶"};

    struct BuiltinRow {
      const char* k;
      const char* const* arr;
      size_t n;
    };
    static constexpr BuiltinRow kTable[] = {
        {"su3", kFallbackNi, 3},
        {"cl3", kFallbackHao, 1},
        {"ji3", kFallbackWo, 1},
        {"2k7", kFallbackDe, 2},
        {"g4", kFallbackShi, 3},
        {"1j4", kFallbackBu, 3},
        {"sucl", kFallbackNiHao, 1},
        {"h0", kFallbackCan, 7},
        {"h03", kFallbackCan3, 1},
        {"h04", kFallbackCan4, 3},
        {"h06", kFallbackCan6, 3},
    };
    for (const auto& row : kTable) {
      if (strcmp(row.k, key) == 0) {
        const size_t n = std::min(row.n, maxOut);
        for (size_t i = 0; i < n; ++i) outCands[i] = row.arr[i];
        return n;
      }
    }
    return 0u;
  }

  size_t prefixLookupBinary(const char* prefix, const char** outCands, size_t maxOut) const {
    if (!buf_ || entryCount_ == 0u || !prefix || !prefix[0] || maxOut == 0u) return 0u;
    const uint8_t* idxBase = buf_ + kHeaderBytes;
    const size_t idxBytes = static_cast<size_t>(entryCount_) * kIndexEntryBytes;
    if (payloadBytes_ < idxBytes) return 0u;
    const uint8_t* poolBase = idxBase + idxBytes;
    const size_t poolMax = payloadBytes_ - idxBytes;
    char norm[7]{};
    size_t pLen = 0u;
    for (; pLen < 6 && prefix[pLen] != '\0'; ++pLen) {
      norm[pLen] = (prefix[pLen] >= 'A' && prefix[pLen] <= 'Z') ? static_cast<char>(prefix[pLen] + 32) : prefix[pLen];
    }
    if (pLen == 0u) return 0u;

    uint32_t lo = 0u;
    uint32_t hi = entryCount_;
    while (lo < hi) {
      const uint32_t mid = lo + (hi - lo) / 2u;
      const uint8_t* rec = idxBase + static_cast<size_t>(mid) * kIndexEntryBytes;
      if (memcmp(rec, norm, 6) < 0) lo = mid + 1u;
      else hi = mid;
    }

    size_t found = 0u;
    for (uint32_t i = lo; i < entryCount_ && found < maxOut && (i - lo) < 48u; ++i) {
      const uint8_t* rec = idxBase + static_cast<size_t>(i) * kIndexEntryBytes;
      if (memcmp(rec, norm, pLen) != 0) break;
      uint32_t off = 0u;
      uint16_t ln = 0u;
      memcpy(&off, rec + 6, 4);
      memcpy(&ln, rec + 10, 2);
      if (static_cast<uint64_t>(off) + static_cast<uint64_t>(ln) > static_cast<uint64_t>(poolMax)) continue;
      const char* p = reinterpret_cast<const char*>(poolBase + off);
      const char* end = p + ln;
      // Take top 2 candidates per matching prefix entry to keep variety across tones/phrases
      size_t perKey = 0u;
      while (p < end && found < maxOut && perKey < 2u) {
        const void* nul = memchr(p, '\0', static_cast<size_t>(end - p));
        if (!nul) break;
        if (*p != '\0') {
          bool dup = false;
          for (size_t d = 0u; d < found; ++d) {
            if (outCands[d][0] == p[0] && strcmp(outCands[d], p) == 0) { dup = true; break; }
          }
          if (!dup) {
            outCands[found++] = p;
            ++perKey;
          }
        }
        p = static_cast<const char*>(nul) + 1;
      }
    }
    return found;
  }

  static size_t prefixLookupBuiltin(const char* prefix, const char** outCands, size_t maxOut) {
    static constexpr const char* kFallbackNi[] = {"\xE4\xBD\xA0", "\xE5\xA6\xB3", "\xE6\x93\xAC"};
    static constexpr const char* kFallbackHao[] = {"\xE5\xA5\xBD"};
    static constexpr const char* kFallbackWo[] = {"\xE6\x88\x91"};
    static constexpr const char* kFallbackDe[] = {"\xE7\x9A\x84", "\xE5\xBE\x97"};
    static constexpr const char* kFallbackShi[] = {"\xE6\x98\xAF", "\xE4\xBA\x8B", "\xE5\xB8\x82"};
    static constexpr const char* kFallbackBu[] = {"\xE4\xB8\x8D", "\xE6\xAD\xA5", "\xE9\x83\xA8"};
    static constexpr const char* kFallbackNiHao[] = {"\xE4\xBD\xA0\xE5\xA5\xBD"};
    struct BuiltinRow { const char* k; const char* const* arr; size_t n; };
    static constexpr const char* kFallbackCan[7] = {"餐", "參", "殘", "慘", "燦", "慚", "蠶"};
    static constexpr const char* kFallbackCan3[1] = {"慘"};
    static constexpr const char* kFallbackCan4[3] = {"燦", "懺", "粲"};
    static constexpr const char* kFallbackCan6[3] = {"殘", "慚", "蠶"};
    static constexpr BuiltinRow kTable[] = {
        {"su3", kFallbackNi, 3}, {"sucl", kFallbackNiHao, 1}, {"cl3", kFallbackHao, 1},
        {"ji3", kFallbackWo, 1}, {"2k7", kFallbackDe, 2}, {"g4", kFallbackShi, 3}, {"1j4", kFallbackBu, 3},
        {"h0", kFallbackCan, 7}, {"h03", kFallbackCan3, 1}, {"h04", kFallbackCan4, 3}, {"h06", kFallbackCan6, 3},
    };
    const size_t pLen = strlen(prefix);
    size_t found = 0u;
    for (const auto& row : kTable) {
      if (found >= maxOut) break;
      if (strncmp(row.k, prefix, pLen) == 0) {
        for (size_t i = 0u; i < row.n && found < maxOut; ++i) outCands[found++] = row.arr[i];
      }
    }
    return found;
  }

  uint8_t* buf_ = nullptr;
  size_t bufLen_ = 0u;
  uint32_t entryCount_ = 0u;
  uint32_t charCount_ = 0u;
  uint32_t payloadBytes_ = 0u;
};

// ===== 2. Portrait / Landscape Adaptive Layout & 3-Layer State Machine =====
enum class Layer : uint8_t {
  Zhuyin = 0,       // 注音
  English = 1,      // 英文 QWERTY
  Symbols = 2,      // 數字與特殊符號 (3頁)
  Handwriting = 3,  // 智慧手寫 (離線英數 + 連網國字)
};

enum class PortraitZhuyinStyle : uint8_t {
  Grouped4x4 = 0,  // Default one-handed 4x4 big-key grouped Zhuyin (114x64px)
  Full11Col = 1,   // Toggleable 11-column full Daqian Zhuyin
};

enum class InputType : uint8_t {
  Text = 0,
  Password = 1,
  Numeric = 2,
  Url = 3,
};

enum class KeyAction : uint8_t {
  Char = 0,
  Backspace = 1,
  Space = 2,
  Enter = 3,
  SwitchLayer = 4,
  Shift = 5,
  ToggleGrouped = 6,
  Candidate = 7,
  Escape = 8,
  ToggleMask = 9,
  ToggleSymPage = 10,
};

// Shared 3-slot keyboard row tables (used identically by ota_0, ota_1, and ota_2)
static constexpr const char* kSharedRowsZh[4] = {"1234567890", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./"};
static constexpr const char* kSharedRowsEn[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
static constexpr const char* kSharedRowsSym1[3] = {"1234567890", "-/:;()$&@\"", ".,?!\'_+#*="};
static constexpr const char* kSharedRowsSym2[3] = {
    "[]{}#%^*+=",
    "_\\|~<>°£¥•",
    ".,?!'\"()/",
};
static constexpr const char* kSharedSym2[30] = {
    "[", "]", "{", "}", "#", "%", "^", "*", "+", "=",
    "_", "\\", "|", "~", "<", ">", "°", "£", "¥", "•",
    ".", ",", "?", "!", "'", "`", "~", ":", ";", "/",
};
static constexpr const char* kSharedNumpad[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "0", "-"};
static constexpr const char* kSharedSymZh[30] = {
    "，", "。", "、", "？", "！", "：", "；", "「", "」", "『",
    "』", "（", "）", "【", "】", "《", "》", "—", "…", "～",
    "·", "°", "％", "＋", "－", "×", "÷", "＝", "＄", "￥",
};

struct KeyRect {
  int16_t x = 0;
  int16_t y = 0;
  int16_t w = 0;
  int16_t h = 0;
  KeyAction action = KeyAction::Char;
  char code = 0;
  const char* label = "";
};

struct LayoutMetrics {
  bool landscape = true;
  int16_t screenW = 800;
  int16_t screenH = 480;
  sticky_perf::DirtyRect editArea{};
  sticky_perf::DirtyRect activeLineRect{};
  sticky_perf::DirtyRect candidateBarRect{};
  sticky_perf::DirtyRect keyboardArea{};
  uint8_t candidateSlots = 8u;
  uint8_t editLines = 3u;
  int16_t keyW = 70;
  int16_t keyH = 56;
  uint8_t cols = 10u;
  uint8_t rows = 5u;
};

struct GboardGeom {
  int kx = 0, ky = 0, kw = 0, kh = 0;
  int gridH = 0;
  int actY = 0, actH = 46;
  int navY = 0, navH = 42;
  int actX[6]{};
  int actW[6]{};
  int navCollapseW = 0;
  int navLangX = 0, navLangW = 0;
};

inline GboardGeom computeGboardGeom(const LayoutMetrics& lm) {
  GboardGeom g{};
  g.kx = lm.keyboardArea.x;
  g.ky = lm.keyboardArea.y;
  g.kw = lm.keyboardArea.w;
  g.kh = lm.keyboardArea.h;
  g.navH = lm.landscape ? 42 : 44;
  g.actH = lm.landscape ? 46 : 48;
  g.gridH = std::max(80, g.kh - g.actH - g.navH - 6);
  g.actY = g.ky + g.gridH + 3;
  g.navY = g.actY + g.actH + 3;
  // Row 5 Gboard proportions: [?123 (14%)] [，(10%)] [Space (36%)] [ㄦ/. (11%)] [⌫ (13%)] [↵送出 (16%)]
  const int pct[6] = {14, 12, 34, 11, 13, 16};
  int cx = g.kx;
  for (int i = 0; i < 6; ++i) {
    g.actX[i] = cx;
    g.actW[i] = (i == 5) ? (g.kx + g.kw - cx) : ((g.kw * pct[i]) / 100);
    cx += g.actW[i];
  }
  g.navCollapseW = (g.kw * 28) / 100;
  g.navLangW = (g.kw * 34) / 100;
  g.navLangX = g.kx + g.kw - g.navLangW;
  return g;
}

inline LayoutMetrics computeLayout(int16_t screenW, int16_t screenH, Layer layer,
                                   PortraitZhuyinStyle pStyle = PortraitZhuyinStyle::Full11Col,
                                   bool hwFullscreen = false) {
  (void)pStyle;
  LayoutMetrics m{};
  m.screenW = screenW;
  m.screenH = screenH;
  m.landscape = (screenW >= screenH);

  if (m.landscape) {
    m.candidateSlots = 8u;
    if (layer == Layer::Handwriting) {
      // Enlarged handwriting canvas (default 244px pad; fullscreen overlay 290px pad + compact 1-line edit)
      const int16_t editH = hwFullscreen ? 36 : 74;
      const int16_t candY = static_cast<int16_t>(8 + editH + 4);
      const int16_t kbY = static_cast<int16_t>(candY + 54);
      const int16_t kbH = static_cast<int16_t>(screenH - kbY - 4);
      m.editLines = hwFullscreen ? 1u : 2u;
      m.editArea = {8, 8, static_cast<int16_t>(screenW - 16), editH, true};
      m.activeLineRect = {8, 8, static_cast<int16_t>(screenW - 16), editH, true};
      m.candidateBarRect = {8, candY, static_cast<int16_t>(screenW - 16), 52, true};
      m.keyboardArea = {8, kbY, static_cast<int16_t>(screenW - 16), kbH, true};
      m.cols = 1u;
      m.rows = 1u;
      m.keyW = static_cast<int16_t>(screenW - 16);
      m.keyH = static_cast<int16_t>(std::max<int>(160, kbH - 94));
    } else {
      m.editLines = 3u;
      m.editArea = {8, 8, static_cast<int16_t>(screenW - 16), 120, true};
      m.activeLineRect = {8, 88, static_cast<int16_t>(screenW - 16), 36, true};
      m.candidateBarRect = {8, 132, static_cast<int16_t>(screenW - 16), 52, true};
      m.keyboardArea = {8, 188, static_cast<int16_t>(screenW - 16), 288, true};
      m.rows = 5u;
      if (layer == Layer::Zhuyin) {
        m.cols = 11u;
        m.keyW = 70;
        m.keyH = 56;
      } else {
        m.cols = 10u;
        m.keyW = 76;
        m.keyH = 56;
      }
    }
  } else {
    m.candidateSlots = 6u;
    if (layer == Layer::Handwriting) {
      // Portrait enlarged handwriting: default 478px tall square-ish pad; fullscreen 606px full-panel pad!
      const int16_t editH = hwFullscreen ? 40 : 144;
      const int16_t candY = static_cast<int16_t>(8 + editH + 4);
      const int16_t kbY = static_cast<int16_t>(candY + 62);
      const int16_t kbH = static_cast<int16_t>(screenH - kbY - 6);
      m.editLines = hwFullscreen ? 1u : 3u;
      m.editArea = {8, 8, static_cast<int16_t>(screenW - 16), editH, true};
      m.activeLineRect = {8, 8, static_cast<int16_t>(screenW - 16), editH, true};
      m.candidateBarRect = {8, candY, static_cast<int16_t>(screenW - 16), 58, true};
      m.keyboardArea = {8, kbY, static_cast<int16_t>(screenW - 16), kbH, true};
      m.cols = 1u;
      m.rows = 1u;
      m.keyW = static_cast<int16_t>(screenW - 16);
      m.keyH = static_cast<int16_t>(std::max<int>(240, kbH - 98));
    } else {
      m.editLines = 9u;
      m.editArea = {8, 8, static_cast<int16_t>(screenW - 16), 404, true};
      m.activeLineRect = {8, 368, static_cast<int16_t>(screenW - 16), 40, true};
      m.candidateBarRect = {8, 416, static_cast<int16_t>(screenW - 16), 58, true};
      m.keyboardArea = {8, 478, static_cast<int16_t>(screenW - 16), 314, true};
      if (layer == Layer::Zhuyin) {
        m.cols = 11u;
        m.rows = 5u;
        m.keyW = 42;
        m.keyH = 58;
      } else {
        m.cols = 10u;
        m.rows = 4u;
        m.keyW = 46;
        m.keyH = 60;
      }
    }
  }
  return m;
}

// Portrait 4x4 grouped big-key Zhuyin clusters (one-handed thumb typing)
struct ZhuyinGroup4x4 {
  const char* label;
  const char* daqianKeys;
};

static constexpr ZhuyinGroup4x4 kPortraitZhuyin4x4[12] = {
    {"\xE3\x84\x85\xE3\x84\x86\xE3\x84\x87\xE3\x84\x88", "1qaz"},  // ㄅㄆㄇㄈ
    {"\xE3\x84\x89\xE3\x84\x8A\xE3\x84\x8B\xE3\x84\x8C", "2wsx"},  // ㄉㄊㄋㄌ
    {"\xE3\x84\x8D\xE3\x84\x8E\xE3\x84\x8F", "edc"},               // ㄍㄎㄏ
    {"\xE3\x84\x90\xE3\x84\x91\xE3\x84\x92", "rfv"},               // ㄐㄑㄒ
    {"\xE3\x84\x93\xE3\x84\x94\xE3\x84\x95\xE3\x84\x96", "5tgb"},  // ㄓㄔㄕㄖ
    {"\xE3\x84\x97\xE3\x84\x98\xE3\x84\x99", "yhn"},               // ㄗㄘㄙ
    {"\xE3\x84\xA7\xE3\x84\xA8\xE3\x84\xA9", "ujm"},               // ㄧㄨㄩ
    {"\xE3\x84\x9A\xE3\x84\x9B\xE3\x84\x9C\xE3\x84\x9D", "8ik,"},  // ㄚㄛㄜㄝ
    {"\xE3\x84\x9E\xE3\x84\x9F\xE3\x84\xA0\xE3\x84\xA1", "9ol."},  // ㄞㄟㄠㄡ
    {"\xE3\x84\xA2\xE3\x84\xA3\xE3\x84\xA4\xE3\x84\xA5", "0p;/"},  // ㄢㄣㄤㄥ
    {"\xE3\x84\xA6\xCB\x99\xCB\x8A", "-76"},                       // ㄦ˙ˊ
    {"\xCB\x87\xCB\x8B", "34"},                                    // ˇˋ
};

// ===== 3. Interactive Keyboard Controller (Dirty-Rect Partial Only + 8ms Beep) =====
class AdaptiveKeyboard {
 public:
  static constexpr size_t kMaxTextBytes = 512u;
  static constexpr size_t kMaxPreeditKeys = 48u;
  static constexpr size_t kMaxCandidates = 32u;
  static constexpr uint16_t kKeyBeepMs = 8u;

  using BeepFn = void (*)(uint16_t ms);

  using GlyphFilterFn = bool (*)(uint32_t cp);

  void setDict(const ZhuyinDict* dict) { dict_ = dict; }
  void setViterbiIme(const taurus_viterbi::TaurusViterbiIme* ime) { viterbiIme_ = ime; }
  void setGlyphFilter(GlyphFilterFn fn) { glyphFilter_ = fn; }
  void setFuzzyToneEnabled(bool en) { fuzzyToneEnabled_ = en; }
  bool fuzzyToneEnabled() const { return fuzzyToneEnabled_; }
  void setCandidateCount(int n) {
    maxCandBarSlots_ = (n >= 3 && n <= 9) ? n : 0;
    clampCandidatePages();
  }
  size_t effectiveCandSlots() const {
    if (maxCandBarSlots_ >= 3 && maxCandBarSlots_ <= 9) {
      return static_cast<size_t>(maxCandBarSlots_);
    }
    return static_cast<size_t>(layout_.candidateSlots > 0 ? layout_.candidateSlots : 1);
  }
  void setReplyHintUcs2(uint16_t ucs2) { replyHintUcs2_ = ucs2; }
  void setPhraseStores(const taurus_phrase::SdPhraseStore* sd, taurus_phrase::ContextLearner* ctx) {
    sdStore_ = sd;
    ctxLearner_ = ctx;
  }

  void init(int16_t screenW, int16_t screenH, const ZhuyinDict* dict = nullptr, BeepFn beepFn = nullptr) {
    dict_ = dict;
    beepFn_ = beepFn;
    layer_ = Layer::Zhuyin;
    lastTextLayer_ = Layer::Zhuyin;
    pStyle_ = PortraitZhuyinStyle::Full11Col;
    shift_ = false;
    inputType_ = InputType::Text;
    passwordVisible_ = false;
    symPage_ = 0u;
    maxLength_ = kMaxTextBytes - 1u;
    text_[0] = '\0';
    textLen_ = 0u;
    preedit_[0] = '\0';
    preeditLen_ = 0u;
    candCount_ = 0u;
    candPage_ = 0u;
    candExpanded_ = false;
    candExpandPage_ = 0u;
    compoundCount_ = 0u;
    activeGroupIdx_ = -1;
    setOrientation(screenW, screenH);
    dirty_.invalidate(0, 0, screenW, screenH, screenW, screenH);
    fullKeyboardRedrawNeeded_ = true;
  }

  void setInputType(InputType t) {
    const bool wasMasked = (inputType_ == InputType::Password && !passwordVisible_);
    const bool newVis = (t != InputType::Password);
    const bool nowMasked = (t == InputType::Password && !newVis);
    const bool visChanged = (wasMasked != nowMasked);
    const bool needSymReset = (t == InputType::Numeric && symPage_ != 0u);
    inputType_ = t;
    passwordVisible_ = newVis;
    if (t == InputType::Numeric) {
      symPage_ = 0u;
      if (layer_ != Layer::Symbols) {
        setLayer(Layer::Symbols);
      } else if (needSymReset) {
        dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w,
                          layout_.keyboardArea.h, layout_.screenW, layout_.screenH);
        fullKeyboardRedrawNeeded_ = true;
      }
    } else if (t == InputType::Password || t == InputType::Url) {
      setLayer(Layer::English);
    }
    if (visChanged && textLen_ > 0u) {
      invalidateTypingStripOnly();
    }
  }

  InputType inputType() const { return inputType_; }
  void setMaxLength(size_t maxLen) {
    maxLength_ = (maxLen > 0u && maxLen < kMaxTextBytes) ? maxLen : (kMaxTextBytes - 1u);
    if (textLen_ > maxLength_) {
      size_t cut = maxLength_;
      while (cut > 0u && (static_cast<uint8_t>(text_[cut]) & 0xC0u) == 0x80u) {
        --cut;
      }
      textLen_ = cut;
      text_[textLen_] = '\0';
      const bool wasExpanded = candExpanded_;
      candPage_ = 0u;
      candExpanded_ = false;
      candExpandPage_ = 0u;
      if (layer_ == Layer::English) {
        refreshEnglishCandidates();
      } else {
        candCount_ = 0u;
        compoundCount_ = 0u;
      }
      invalidateTypingStripOnly();
      if (wasExpanded) {
        dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w,
                          layout_.keyboardArea.h, layout_.screenW, layout_.screenH);
        fullKeyboardRedrawNeeded_ = true;
      }
    }
  }
  size_t maxLength() const { return maxLength_; }
  bool isPasswordVisible() const { return passwordVisible_; }
  void togglePasswordVisible() {
    if (inputType_ != InputType::Password) return;
    passwordVisible_ = !passwordVisible_;
    if (textLen_ > 0u) {
      invalidateTypingStripOnly();
    }
    triggerBeep();
  }
  uint8_t symPage() const { return symPage_; }
  bool isSymPage2() const { return symPage_ == 1u; }
  void toggleSymPage() {
    if (layer_ != Layer::Symbols) return;
    symPage_ = static_cast<uint8_t>((symPage_ + 1u) % 3u);
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }
  void appendSymbolUtf8(const char* s) {
    if (!s || !s[0]) return;
    const size_t before = textLen_;
    appendUtf8(s);
    if (textLen_ == before) return;
    const bool wasExpanded = candExpanded_;
    candCount_ = 0u;
    candPage_ = 0u;
    candExpanded_ = false;
    candExpandPage_ = 0u;
    compoundCount_ = 0u;
    triggerBeep();
    invalidateTypingStripOnly();
    if (wasExpanded) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w,
                        layout_.keyboardArea.h, layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
  }
  void setText(const char* initial) {
    const bool wasExpanded = candExpanded_;
    const bool hadState = (textLen_ > 0u || preeditLen_ > 0u || candCount_ > 0u || compoundCount_ > 0u || wasExpanded);
    text_[0] = '\0';
    textLen_ = 0u;
    preedit_[0] = '\0';
    preeditLen_ = 0u;
    candCount_ = 0u;
    candPage_ = 0u;
    candExpanded_ = false;
    candExpandPage_ = 0u;
    compoundCount_ = 0u;
    if (initial && initial[0]) {
      const size_t cap = std::min(maxLength_, kMaxTextBytes - 1u);
      size_t n = strlen(initial);
      if (n > cap) {
        n = cap;
        while (n > 0u && (static_cast<uint8_t>(initial[n]) & 0xC0u) == 0x80u) {
          --n;
        }
      }
      if (n > 0u) {
        memcpy(text_, initial, n);
        textLen_ = n;
        text_[textLen_] = '\0';
      }
    }
    if (layer_ == Layer::English) refreshEnglishCandidates();
    if (!hadState && textLen_ == 0u && candCount_ == 0u) return;
    invalidateTypingStripOnly();
    if (wasExpanded) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
  }
  size_t formatPreeditSymbols(char* out, size_t outSz) const {
    if (!out || outSz == 0u) return 0u;
    out[0] = '\0';
    size_t pos = 0u;
    for (size_t i = 0u; i < preeditLen_ && pos + 5u < outSz; ++i) {
      const char* s = ZhuyinDict::daqianKeyToSymbol(preedit_[i]);
      if (s) {
        pos += static_cast<size_t>(snprintf(out + pos, outSz - pos, "%s", s));
      } else if (pos + 2u < outSz) {
        out[pos++] = preedit_[i];
        out[pos] = '\0';
      }
    }
    return pos;
  }

  size_t formatEditLine(char* out, size_t outSz) const {
    if (!out || outSz == 0u) return 0u;
    char txtBuf[256] = "";
    size_t txtLen = formatDisplayText(txtBuf, sizeof(txtBuf));
    auto clampUtf8 = [](char* buf, size_t len, size_t maxBytes) -> size_t {
      if (len > maxBytes) {
        len = maxBytes;
        while (len > 0u && (static_cast<uint8_t>(buf[len]) & 0xC0u) == 0x80u) {
          --len;
        }
        buf[len] = '\0';
      }
      return len;
    };
    int n = 0;
    if (preeditLen_ > 0u) {
      clampUtf8(txtBuf, txtLen, 180u);
      char symBuf[64] = "";
      size_t symLen = formatPreeditSymbols(symBuf, sizeof(symBuf));
      clampUtf8(symBuf, symLen, 60u);
      n = snprintf(out, outSz, "%s [%s]_", txtBuf, symBuf);
    } else {
      clampUtf8(txtBuf, txtLen, 240u);
      n = snprintf(out, outSz, "%s_", txtBuf);
    }
    if (n <= 0) { out[0] = '\0'; return 0u; }
    return std::min(static_cast<size_t>(n), outSz - 1u);
  }

  size_t formatDisplayText(char* out, size_t outSz) const {
    if (!out || outSz == 0u) return 0u;
    if (inputType_ == InputType::Password && !passwordVisible_) {
      size_t n = 0u;
      for (size_t i = 0u; i < textLen_ && n + 1u < outSz; ++i) {
        if ((static_cast<uint8_t>(text_[i]) & 0xC0u) != 0x80u) out[n++] = '*';
      }
      out[n] = '\0';
      return n;
    }
    size_t n = std::min(textLen_, outSz - 1u);
    if (n < textLen_) {
      while (n > 0u && (static_cast<uint8_t>(text_[n]) & 0xC0u) == 0x80u) {
        --n;
      }
    }
    memcpy(out, text_, n);
    out[n] = '\0';
    return n;
  }

  void setOrientation(int16_t screenW, int16_t screenH) {
    if (screenW == layout_.screenW && screenH == layout_.screenH) return;
    layout_ = computeLayout(screenW, screenH, layer_, pStyle_, hwFullscreen_);
    clampCandidatePages();
    dirty_.invalidate(0, 0, screenW, screenH, screenW, screenH);
    fullKeyboardRedrawNeeded_ = true;
  }

  void setLayer(Layer next) {
    if (next == Layer::Handwriting && !allowHandwriting_) return;
    if (layer_ == next) return;
    if (next != Layer::Symbols) lastTextLayer_ = next;
    layer_ = next;
    if (preeditLen_ > 0u || candCount_ > 0u || compoundCount_ > 0u) {
      preedit_[0] = '\0';
      preeditLen_ = 0u;
      candCount_ = 0u;
      candPage_ = 0u;
      compoundCount_ = 0u;
    }
    candExpanded_ = false;
    candExpandPage_ = 0u;
    activeGroupIdx_ = -1;
    if (layer_ == Layer::Symbols) symPage_ = 0u;
    if (layer_ == Layer::English) refreshEnglishCandidates();
    layout_ = computeLayout(layout_.screenW, layout_.screenH, layer_, pStyle_, hwFullscreen_);
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    dirty_.invalidate(layout_.candidateBarRect.x, layout_.candidateBarRect.y, layout_.candidateBarRect.w,
                      layout_.candidateBarRect.h, layout_.screenW, layout_.screenH);
    dirty_.invalidate(layout_.editArea.x, layout_.editArea.y, layout_.editArea.w, layout_.editArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }

  void setAllowHandwriting(bool allow) {
    allowHandwriting_ = allow;
    if (!allowHandwriting_) {
      hwFullscreen_ = false;
      if (layer_ == Layer::Handwriting) setLayer(Layer::Zhuyin);
    }
  }
  bool allowHandwriting() const { return allowHandwriting_; }
  bool isHwFullscreen() const { return hwFullscreen_; }
  void setHwFullscreen(bool on) {
    if (on && (!allowHandwriting_ || layer_ != Layer::Handwriting)) return;
    if (hwFullscreen_ == on) return;
    hwFullscreen_ = on;
    if (layer_ != Layer::Handwriting) return;
    layout_ = computeLayout(layout_.screenW, layout_.screenH, layer_, pStyle_, hwFullscreen_);
    clampCandidatePages();
    dirty_.invalidate(0, 0, layout_.screenW, layout_.screenH, layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }
  void toggleHwFullscreen() { setHwFullscreen(!hwFullscreen_); }

  void toggleSymbolsLayer() {
    if (layer_ == Layer::Symbols) {
      setLayer((lastTextLayer_ == Layer::Symbols) ? Layer::Zhuyin : lastTextLayer_);
    } else {
      symPage_ = 0u;
      setLayer(Layer::Symbols);
    }
  }

  void cycleLayer() {
    if (layer_ == Layer::Zhuyin) setLayer(Layer::English);
    else if (layer_ == Layer::English) setLayer(allowHandwriting_ ? Layer::Handwriting : Layer::Zhuyin);
    else setLayer(Layer::Zhuyin);
  }

  void togglePortraitZhuyinStyle() {
    if (layer_ != Layer::Zhuyin) return;
    if (pStyle_ == PortraitZhuyinStyle::Full11Col && activeGroupIdx_ == -1) return;
    pStyle_ = PortraitZhuyinStyle::Full11Col;
    activeGroupIdx_ = -1;
    layout_ = computeLayout(layout_.screenW, layout_.screenH, layer_, pStyle_, hwFullscreen_);
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }

  // Typing a key NEVER invalidates the static keyboard area; only invalidates active input line + candidate bar!
  bool pressKey(char code) {
    if (layer_ == Layer::Zhuyin) {
      auto isTone = [](char c) { return c == '3' || c == '4' || c == '6' || c == '7'; };
      // Ignore orphan leading tone marks or consecutive duplicate tones that stall preedit
      if (isTone(code) && (preeditLen_ == 0u || isTone(preedit_[preeditLen_ - 1u]))) {
        return false;
      }
      // Auto-commit completed syllable when user starts typing next Zhuyin consonant after a tone mark
      if ((!viterbiIme_ || !viterbiIme_->isLoaded() || preeditLen_ >= 38u) &&
          preeditLen_ > 0u && isTone(preedit_[preeditLen_ - 1u]) && !isTone(code) &&
          candCount_ > 0u && candidates_[0]) {
        const char* picked = candidates_[0];
        recordMru(preedit_, picked);
        appendUtf8(picked);
        preedit_[0] = '\0';
        preeditLen_ = 0u;
        candCount_ = 0u;
        candPage_ = 0u;
      }
      if (preeditLen_ < kMaxPreeditKeys) {
        triggerBeep();
        preedit_[preeditLen_++] = code;
        preedit_[preeditLen_] = '\0';
        refreshCandidates();
        invalidateTypingStripOnly();
        if (candExpanded_) {
          candExpandPage_ = 0u;
          if (candCount_ == 0u) candExpanded_ = false;
          dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                            layout_.screenW, layout_.screenH);
          fullKeyboardRedrawNeeded_ = true;
        }
        return true;
      }
      return false;
    }
    char out = code;
    if (layer_ == Layer::English && shift_ && out >= 'a' && out <= 'z') {
      out = static_cast<char>(out - 32);
    }
    const size_t before = textLen_;
    appendChar(out);
    if (textLen_ == before) return false;
    triggerBeep();
    refreshEnglishCandidates();
    invalidateTypingStripOnly();
    if (candExpanded_) {
      candExpandPage_ = 0u;
      if (candCount_ == 0u) candExpanded_ = false;
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
    return true;
  }

  // Portrait 4x4 grouped Zhuyin key press: cycles/expands symbols in the group into preedit
  bool pressPortraitGroup(uint8_t groupIdx, uint8_t subIdx = 0u) {
    if (groupIdx >= 12u) return false;
    const char* keys = kPortraitZhuyin4x4[groupIdx].daqianKeys;
    const size_t n = strlen(keys);
    if (n == 0u) return false;
    activeGroupIdx_ = static_cast<int8_t>(groupIdx);
    return pressKey(keys[subIdx % n]);
  }

  bool selectCandidate(size_t idx) {
    if (idx >= candCount_ || !candidates_[idx]) return false;
    const char* picked = candidates_[idx];
    if (layer_ == Layer::English && preeditLen_ == 0u) {
      // Replace trailing ASCII prefix with learned English/ticker token
      size_t pLen = 0u;
      while (pLen < textLen_ && pLen < 12u) {
        char ch = text_[textLen_ - 1u - pLen];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) ++pLen;
        else break;
      }
      const size_t cap = std::min(maxLength_, kMaxTextBytes - 1u);
      if (textLen_ - pLen + strlen(picked) > cap) return false;
      triggerBeep();
      textLen_ -= pLen;
      text_[textLen_] = '\0';
      if (ctxLearner_) ctxLearner_->boostWord(picked, 3u);
      appendUtf8(picked);
      candCount_ = 0u;
      candPage_ = 0u;
      const bool wasExpanded = candExpanded_;
      candExpanded_ = false;
      candExpandPage_ = 0u;
      invalidateTypingStripOnly();
      if (wasExpanded) {
        dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                          layout_.screenW, layout_.screenH);
        fullKeyboardRedrawNeeded_ = true;
      }
      return true;
    }
    if (preedit_[0] != '\0') recordMru(preedit_, picked);
    if (ctxLearner_ && picked && strlen(picked) >= 4u) ctxLearner_->boostWord(picked, 3u);

    // If user picked a shorter prefix word (even at slot 0, e.g. MRU-promoted), keep remaining tail syllables
    if (viterbiIme_ && viterbiIme_->isLoaded() && preeditLen_ > 0u) {
      uint16_t syls[12]{};
      const int nSyls = viterbiIme_->splitDaqianToSyllables(preedit_, syls, 12);
      int pickedChars = 0;
      for (const char* q = picked; *q; ) {
        uint8_t b = static_cast<uint8_t>(*q);
        size_t cl = ((b & 0xE0u) == 0xC0u) ? 2u : (((b & 0xF0u) == 0xE0u) ? 3u : (((b & 0xF8u) == 0xF0u) ? 4u : 1u));
        size_t step = 0u;
        while (step < cl && q[step] != '\0') ++step;
        if (step == 0u) break;
        q += step;
        ++pickedChars;
      }
      // Use <= nSyls so a dangling trailing initial (e.g. 'hk4g41' -> '測試' + '1') is retained
      if (nSyls >= 2 && pickedChars >= 1 && pickedChars <= nSyls) {
        size_t tailOff = taurus_viterbi::TaurusViterbiIme::tailDaqianOffset(preedit_, pickedChars);
        if (tailOff > 0u && tailOff < preeditLen_) {
          const size_t beforeLen = textLen_;
          appendUtf8(picked);
          if (textLen_ == beforeLen && picked[0] != '\0') return false;
          triggerBeep();
          size_t rem = preeditLen_ - tailOff;
          memmove(preedit_, preedit_ + tailOff, rem);
          preedit_[rem] = '\0';
          preeditLen_ = rem;
          const bool wasExpanded = candExpanded_;
          candExpanded_ = false;
          candExpandPage_ = 0u;
          refreshCandidates();
          invalidateTypingStripOnly();
          if (wasExpanded) {
            dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                              layout_.screenW, layout_.screenH);
            fullKeyboardRedrawNeeded_ = true;
          }
          return true;
        }
      }
    }

    const size_t beforeLen = textLen_;
    appendUtf8(picked);
    if (textLen_ == beforeLen && picked[0] != '\0') return false;
    triggerBeep();
    preedit_[0] = '\0';
    preeditLen_ = 0u;
    candCount_ = 0u;
    candPage_ = 0u;
    const bool wasExpanded = candExpanded_;
    candExpanded_ = false;
    candExpandPage_ = 0u;
    if (dict_ && picked && picked[0] != '\0') {
      const size_t plen = strlen(picked);
      size_t start = plen;
      while (start > 0u && (static_cast<uint8_t>(picked[start - 1u]) & 0xC0u) == 0x80u) {
        --start;
      }
      if (start > 0u) --start;
      const size_t clen = plen - start;
      if (clen > 0u && clen <= 4u) {
        char predKey[7]{};
        predKey[0] = '>';
        memcpy(predKey + 1, picked + start, clen);
        const char* predTmp[kMaxCandidates]{};
        const size_t pn = dict_->lookup(predKey, predTmp, kMaxCandidates);
        for (size_t i = 0u; i < pn; ++i) appendUniqueCand(predTmp[i], kMaxCandidates);
      }
    }
    invalidateTypingStripOnly();
    if (wasExpanded) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
    return true;
  }

  void clearPreedit() {
    if (preeditLen_ == 0u) return;
    triggerBeep();
    const bool wasExpanded = candExpanded_;
    preedit_[0] = '\0';
    preeditLen_ = 0u;
    candCount_ = 0u;
    candPage_ = 0u;
    candExpanded_ = false;
    candExpandPage_ = 0u;
    compoundCount_ = 0u;
    invalidateTypingStripOnly();
    if (wasExpanded) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
  }

  void pressBackspace() {
    if (preeditLen_ == 0u && textLen_ == 0u) return;
    triggerBeep();
    if (preeditLen_ > 0u) {
      preedit_[--preeditLen_] = '\0';
      refreshCandidates();
      invalidateTypingStripOnly();
      if (candExpanded_) {
        candExpandPage_ = 0u;
        if (candCount_ == 0u) candExpanded_ = false;
        dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                          layout_.screenW, layout_.screenH);
        fullKeyboardRedrawNeeded_ = true;
      }
      return;
    }
    if (textLen_ > 0u) {
      // Pop last UTF-8 codepoint
      while (textLen_ > 0u && (static_cast<uint8_t>(text_[textLen_ - 1u]) & 0xC0u) == 0x80u) {
        --textLen_;
      }
      if (textLen_ > 0u) --textLen_;
      text_[textLen_] = '\0';
      if (layer_ == Layer::English) {
        refreshEnglishCandidates();
      } else {
        candCount_ = 0u;
        candPage_ = 0u;
        compoundCount_ = 0u;
      }
      invalidateTypingStripOnly();
      if (candExpanded_) {
        candExpandPage_ = 0u;
        if (candCount_ == 0u) candExpanded_ = false;
        dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                          layout_.screenW, layout_.screenH);
        fullKeyboardRedrawNeeded_ = true;
      }
    }
  }

  void pressSpace() {
    if (layer_ == Layer::Zhuyin && candCount_ > 0u) {
      selectCandidate(0u);
      return;
    }
    const size_t before = textLen_;
    appendChar(' ');
    if (textLen_ == before) return;
    const bool wasExpanded = candExpanded_;
    if (candCount_ > 0u || candExpanded_ || compoundCount_ > 0u) {
      candCount_ = 0u;
      candPage_ = 0u;
      candExpanded_ = false;
      candExpandPage_ = 0u;
      compoundCount_ = 0u;
    }
    triggerBeep();
    invalidateTypingStripOnly();
    if (wasExpanded) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
  }

  void setShift(bool on) {
    if (on && layer_ != Layer::English) return;
    if (shift_ == on) return;
    shift_ = on;
    if (layer_ == Layer::English) {
      dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                        layout_.screenW, layout_.screenH);
      fullKeyboardRedrawNeeded_ = true;
    }
  }
  bool isShift() const { return shift_; }
  Layer layer() const { return layer_; }
  PortraitZhuyinStyle portraitStyle() const { return pStyle_; }
  const LayoutMetrics& layout() const { return layout_; }
  const char* text() const { return text_; }
  const char* preedit() const { return preedit_; }
  size_t candidateCount() const { return candCount_; }
  const char* candidate(size_t i) const { return (i < candCount_) ? candidates_[i] : nullptr; }
  bool isCandExpanded() const { return candExpanded_ && candCount_ > 0u; }
  size_t candExpandCapacity() const { return layout_.landscape ? 32u : 24u; }
  size_t candExpandPageCount() const {
    if (candCount_ == 0u) return 0u;
    const size_t cap = candExpandCapacity();
    return (candCount_ + cap - 1u) / cap;
  }
  size_t candExpandPage() const { return candExpandPage_; }
  void prevCandExpandPage() {
    const size_t pages = candExpandPageCount();
    if (pages <= 1u) { candExpandPage_ = 0u; return; }
    if (candExpandPage_ >= pages) candExpandPage_ = pages - 1u;
    candExpandPage_ = (candExpandPage_ == 0u) ? (pages - 1u) : (candExpandPage_ - 1u);
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }
  void nextCandExpandPage() {
    const size_t pages = candExpandPageCount();
    if (pages <= 1u) { candExpandPage_ = 0u; return; }
    if (candExpandPage_ >= pages) candExpandPage_ = 0u;
    candExpandPage_ = (candExpandPage_ + 1u) % pages;
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }
  void setCandExpanded(bool on) {
    const bool next = on && (candCount_ > 0u);
    if (next == candExpanded_ && (!next || candExpandPage_ == 0u)) {
      candExpandPage_ = 0u;
      return;
    }
    candExpanded_ = next;
    candExpandPage_ = 0u;
    dirty_.invalidate(layout_.keyboardArea.x, layout_.keyboardArea.y, layout_.keyboardArea.w, layout_.keyboardArea.h,
                      layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = true;
    triggerBeep();
  }
  void toggleCandExpanded() { setCandExpanded(!candExpanded_); }

  bool hasMoreCandidates() const {
    return candCount_ > effectiveCandSlots();
  }
  size_t candidatePageCapacity() const {
    const size_t slots = effectiveCandSlots();
    if (candCount_ <= slots) return slots;
    return (slots > 1u) ? (slots - 1u) : 1u;
  }
  size_t candidatePageCount() const {
    if (candCount_ == 0u) return 0u;
    const size_t cap = candidatePageCapacity();
    return (candCount_ + cap - 1u) / cap;
  }
  size_t visibleCandidateCount() const {
    if (candCount_ == 0u) return 0u;
    const size_t cap = candidatePageCapacity();
    const size_t start = candPage_ * cap;
    if (start >= candCount_) return 0u;
    const size_t rem = candCount_ - start;
    const size_t shown = (rem < cap) ? rem : cap;
    return hasMoreCandidates() ? (shown + 1u) : shown;
  }
  const char* visibleCandidate(size_t slotIdx) const {
    const size_t cap = candidatePageCapacity();
    const size_t start = candPage_ * cap;
    if (start >= candCount_) return nullptr;
    const size_t rem = candCount_ - start;
    const size_t shown = (rem < cap) ? rem : cap;
    if (hasMoreCandidates() && slotIdx == shown) return "▶";
    if (slotIdx < shown) return candidates_[start + slotIdx];
    return nullptr;
  }
  size_t candidatePage() const { return candPage_; }
  void prevCandidatePage() {
    const size_t pages = candidatePageCount();
    if (pages <= 1u) { candPage_ = 0u; return; }
    if (candPage_ >= pages) candPage_ = pages - 1u;
    candPage_ = (candPage_ == 0u) ? (pages - 1u) : (candPage_ - 1u);
    triggerBeep();
    invalidateTypingStripOnly();
  }
  void nextCandidatePage() {
    const size_t pages = candidatePageCount();
    if (pages <= 1u) { candPage_ = 0u; return; }
    if (candPage_ >= pages) candPage_ = 0u;
    candPage_ = (candPage_ + 1u) % pages;
    triggerBeep();
    invalidateTypingStripOnly();
  }
  bool selectVisibleCandidate(size_t slotIdx) {
    const size_t cap = candidatePageCapacity();
    const size_t start = candPage_ * cap;
    if (start >= candCount_) return false;
    const size_t rem = candCount_ - start;
    const size_t shown = (rem < cap) ? rem : cap;
    if (hasMoreCandidates() && slotIdx == shown) {
      nextCandidatePage();
      return false;
    }
    if (slotIdx < shown) return selectCandidate(start + slotIdx);
    return false;
  }

  bool consumeFullKeyboardRedrawFlag() {
    const bool f = fullKeyboardRedrawNeeded_;
    fullKeyboardRedrawNeeded_ = false;
    return f;
  }

  sticky_perf::DirtyRect consumeDirtyRect() {
    const auto r = dirty_.alignedRect(layout_.screenW, layout_.screenH);
    dirty_.reset();
    return r;
  }

 public:
  void triggerBeep() const {
    if (beepFn_) beepFn_(kKeyBeepMs);
  }

 private:
  void invalidateTypingStripOnly() {
    dirty_.invalidate(layout_.activeLineRect.x, layout_.activeLineRect.y, layout_.activeLineRect.w,
                      layout_.activeLineRect.h, layout_.screenW, layout_.screenH);
    dirty_.invalidate(layout_.candidateBarRect.x, layout_.candidateBarRect.y, layout_.candidateBarRect.w,
                      layout_.candidateBarRect.h, layout_.screenW, layout_.screenH);
    fullKeyboardRedrawNeeded_ = false;
  }

  size_t lookupWithDict(const char* key, const char** out, size_t maxOut) const {
    if (!key || !key[0] || maxOut == 0u) return 0u;
    if (dict_) return dict_->lookup(key, out, maxOut);
    ZhuyinDict fallback;
    return fallback.lookup(key, out, maxOut);
  }

  size_t prefixLookupWithDict(const char* prefix, const char** out, size_t maxOut) const {
    if (!prefix || !prefix[0] || maxOut == 0u) return 0u;
    if (dict_) return dict_->prefixLookup(prefix, out, maxOut);
    ZhuyinDict fallback;
    return fallback.prefixLookup(prefix, out, maxOut);
  }

  void clampCandidatePages() {
    const size_t cPages = candidatePageCount();
    if (cPages == 0u) candPage_ = 0u;
    else if (candPage_ >= cPages) candPage_ = cPages - 1u;
    const size_t ePages = candExpandPageCount();
    if (ePages == 0u) candExpandPage_ = 0u;
    else if (candExpandPage_ >= ePages) candExpandPage_ = ePages - 1u;
  }

  bool hasRenderableGlyphs(const char* w) const {
    if (!glyphFilter_ || !w) return true;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(w);
    while (*p) {
      uint32_t cp = 0u;
      if (*p < 0x80u) {
        cp = *p++;
      } else if ((*p & 0xE0u) == 0xC0u) {
        if ((p[1] & 0xC0u) != 0x80u) return false;
        cp = (static_cast<uint32_t>(p[0] & 0x1Fu) << 6) | static_cast<uint32_t>(p[1] & 0x3Fu);
        if (cp < 0x80u) return false;
        p += 2;
      } else if ((*p & 0xF0u) == 0xE0u) {
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) return false;
        cp = (static_cast<uint32_t>(p[0] & 0x0Fu) << 12) |
             (static_cast<uint32_t>(p[1] & 0x3Fu) << 6) |
             static_cast<uint32_t>(p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        p += 3;
      } else if ((*p & 0xF8u) == 0xF0u) {
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u || (p[3] & 0xC0u) != 0x80u) return false;
        cp = (static_cast<uint32_t>(p[0] & 0x07u) << 18) |
             (static_cast<uint32_t>(p[1] & 0x3Fu) << 12) |
             (static_cast<uint32_t>(p[2] & 0x3Fu) << 6) |
             static_cast<uint32_t>(p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return false;
        p += 4;
      } else {
        return false;
      }
      if (!glyphFilter_(cp)) return false;
    }
    return true;
  }

  void appendUniqueCand(const char* w, size_t maxC) {
    if (!w || !w[0] || candCount_ >= maxC || candCount_ >= kMaxCandidates) return;
    if (!hasRenderableGlyphs(w)) return;
    char clean[48]{};
    const size_t slen = strlen(w);
    size_t n = (slen < sizeof(clean) - 1u) ? slen : (sizeof(clean) - 1u);
    while (n > 0u && n < slen && (static_cast<uint8_t>(w[n]) & 0xC0u) == 0x80u) --n;
    if (n == 0u) return;
    memcpy(clean, w, n);
    clean[n] = '\0';
    for (size_t i = 0u; i < candCount_; ++i) {
      if (candidates_[i] && strcmp(candidates_[i], clean) == 0) return;
    }
    memcpy(candText_[candCount_], clean, n + 1u);
    candidates_[candCount_] = candText_[candCount_];
    ++candCount_;
  }

  void refreshEnglishCandidates() {
    candCount_ = 0u;
    candPage_ = 0u;
    if (!ctxLearner_ || textLen_ == 0u) return;
    size_t pLen = 0u;
    while (pLen < textLen_ && pLen < 12u) {
      char ch = text_[textLen_ - 1u - pLen];
      if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) ++pLen;
      else break;
    }
    if (pLen < 1u) return;
    char prefix[16]{};
    memcpy(prefix, text_ + (textLen_ - pLen), pLen);
    prefix[pLen] = '\0';
    const char* matches[8]{};
    size_t n = ctxLearner_->matchAsciiPrefix(prefix, matches, 8u);
    for (size_t i = 0u; i < n && candCount_ < kMaxCandidates; ++i) {
      appendUniqueCand(matches[i], kMaxCandidates);
    }
  }

  void refreshCandidates() {
    candCount_ = 0u;
    candPage_ = 0u;
    compoundCount_ = 0u;
    if (preeditLen_ == 0u) return;
    const size_t maxC = kMaxCandidates;
    // 2..4-symbol Zhuyin initialism (2字限聲母; 3~4字支援 u/j/m 零聲母介音: e.g. ajw -> 沒問題, jr2 -> 我覺得)
    if (preeditLen_ >= 2u && preeditLen_ <= 4u) {
      bool allInit = true;
      const bool allowMedial = (preeditLen_ >= 3u);
      for (size_t k = 0u; k < preeditLen_; ++k) {
        const bool ok = allowMedial
            ? taurus_phrase::isZhuyinLeadDaqian(preedit_[k])
            : taurus_phrase::isZhuyinInitialDaqian(preedit_[k]);
        if (!ok) { allInit = false; break; }
      }
      if (allInit) {
        const char* initTmp[12]{};
        const size_t in = taurus_phrase::lookupInitialismN(preedit_, initTmp, 12u, sdStore_);
        for (size_t j = 0u; j < in; ++j) appendUniqueCand(initTmp[j], maxC);
      }
    }

    if (viterbiIme_ && viterbiIme_->isLoaded()) {
      uint16_t syls[12]{};
      const int nSyls = viterbiIme_->splitDaqianToSyllables(preedit_, syls, 12);
      if (nSyls > 0) {
        uint16_t prevUcs2 = taurus_viterbi::lastUtf8Ucs2(text_, textLen_);
        if (prevUcs2 == 0u) prevUcs2 = replyHintUcs2_;
        int vOff = 0;
        if (preeditLen_ >= 2u) {
          const char lastCh = preedit_[preeditLen_ - 1u];
          const char prevCh = preedit_[preeditLen_ - 2u];
          if (taurus_viterbi::daqianGroup(lastCh) == 1u &&
              taurus_viterbi::daqianGroup(prevCh) >= 2u) {
            const int tn = viterbiIme_->collectTrailingInitialCandidates(
                syls, nSyls, lastCh, prevUcs2, viterbiCands_, static_cast<int>(maxC), fuzzyToneEnabled_);
            for (int j = 0; j < tn; ++j) appendUniqueCand(viterbiCands_[j], maxC);
            vOff = tn;
          }
        }
        if (vOff < static_cast<int>(maxC)) {
          const int vn = viterbiIme_->collectCandidates(
              syls, nSyls, prevUcs2, viterbiCands_ + vOff, static_cast<int>(maxC) - vOff, fuzzyToneEnabled_);
          for (int j = 0; j < vn; ++j) appendUniqueCand(viterbiCands_[vOff + j], maxC);
        }
      }
    }

    if (candCount_ < maxC) {
      const char* exactTmp[kMaxCandidates]{};
      const size_t en = lookupWithDict(preedit_, exactTmp, maxC);
      for (size_t j = 0u; j < en; ++j) appendUniqueCand(exactTmp[j], maxC);
    }

    // Mobile-style 1st/2nd Zhuyin prefix prediction: skip once user specifies a tone mark
    // or when Viterbi/exact lookups already fill the primary candidate page.
    const char lastK = preedit_[preeditLen_ - 1u];
    const bool endsWithTone = (lastK == '3' || lastK == '4' || lastK == '6' || lastK == '7');
    if (!endsWithTone && candCount_ < 8u && candCount_ < maxC && preeditLen_ >= 1u) {
      const char* pTmp[kMaxCandidates]{};
      const size_t pn = prefixLookupWithDict(preedit_, pTmp, maxC);
      for (size_t j = 0u; j < pn; ++j) appendUniqueCand(pTmp[j], maxC);
    }

    // Fuzzy Zhuyin + tone-relaxed fallback (P1-6)
    if (fuzzyToneEnabled_ && candCount_ < 8u && candCount_ < maxC) {
      if (endsWithTone && preeditLen_ >= 2u) {
        char baseKey[kMaxPreeditKeys + 1u]{};
        memcpy(baseKey, preedit_, preeditLen_ - 1u);
        baseKey[preeditLen_ - 1u] = '\0';
        const char* tTmp[kMaxCandidates]{};
        static constexpr char kAltTones[] = {'\0', '6', '3', '4', '7'};
        for (char at : kAltTones) {
          if (at == lastK) continue;
          char altKey[kMaxPreeditKeys + 2u]{};
          if (at) snprintf(altKey, sizeof(altKey), "%s%c", baseKey, at);
          else snprintf(altKey, sizeof(altKey), "%s", baseKey);
          const size_t tn = lookupWithDict(altKey, tTmp, maxC);
          for (size_t j = 0u; j < tn; ++j) appendUniqueCand(tTmp[j], maxC);
        }
      }
      static constexpr char kFuzA[] = {'5', 'y', 't', 'h', 'g', 'n', 'p', '/', '0', ';'};
      static constexpr char kFuzB[] = {'y', '5', 'h', 't', 'n', 'g', '/', 'p', ';', '0'};
      char fuz[kMaxPreeditKeys + 1u]{};
      const char* tmp[kMaxCandidates]{};
      memcpy(fuz, preedit_, preeditLen_ + 1u);
      for (size_t pos = 0u; pos < preeditLen_ && candCount_ < maxC; ++pos) {
        const char orig = fuz[pos];
        for (size_t fp = 0u; fp < sizeof(kFuzA); ++fp) {
          if (orig == kFuzA[fp]) {
            fuz[pos] = kFuzB[fp];
            const size_t n = lookupWithDict(fuz, tmp, maxC);
            for (size_t j = 0u; j < n; ++j) appendUniqueCand(tmp[j], maxC);
            fuz[pos] = orig;
            break;  // kFuzA entries are unique; skip remaining fuzzy table scan.
          }
        }
      }
    }

    // 2-syllable continuous auto-composition when no exact single-key match
    if (candCount_ == 0u && preeditLen_ >= 2u) {
      for (size_t sp = 1u; sp < preeditLen_ && candCount_ < maxC && compoundCount_ < kMaxCompoundSlots; ++sp) {
        char left[kMaxPreeditKeys + 1u]{};
        char right[kMaxPreeditKeys + 1u]{};
        memcpy(left, preedit_, sp);
        left[sp] = '\0';
        memcpy(right, preedit_ + sp, preeditLen_ - sp + 1u);
        const char* cL[2]{};
        const char* cR[2]{};
        const size_t nL = lookupWithDict(left, cL, 2u);
        const size_t nR = lookupWithDict(right, cR, 2u);
        if (nL > 0u && nR > 0u && cL[0] && cR[0]) {
          for (size_t li = 0u; li < nL && compoundCount_ < kMaxCompoundSlots && candCount_ < maxC; ++li) {
            for (size_t ri = 0u; ri < nR && compoundCount_ < kMaxCompoundSlots && candCount_ < maxC; ++ri) {
              if (!cL[li] || !cR[ri]) continue;
              char* slot = compoundBuf_[compoundCount_];
              const size_t l1 = strlen(cL[li]);
              const size_t l2 = strlen(cR[ri]);
              if (l1 + l2 < sizeof(compoundBuf_[0])) {
                memcpy(slot, cL[li], l1);
                memcpy(slot + l1, cR[ri], l2 + 1u);
                ++compoundCount_;
                appendUniqueCand(slot, maxC);
              }
            }
          }
          // Always offer top single-char fallbacks for first syllable when Viterbi is unavailable
          for (size_t li = 0u; li < nL && candCount_ < maxC; ++li) appendUniqueCand(cL[li], maxC);
        }
      }
    }

    // 3-syllable continuous auto-composition when no exact/2-syllable match
    if (candCount_ == 0u && preeditLen_ >= 3u) {
      for (size_t s1 = 1u; s1 + 1u < preeditLen_ && candCount_ < maxC && compoundCount_ < kMaxCompoundSlots; ++s1) {
        char p1[kMaxPreeditKeys + 1u]{};
        memcpy(p1, preedit_, s1);
        p1[s1] = '\0';
        const char* c1[1]{};
        if (lookupWithDict(p1, c1, 1u) == 0u || !c1[0]) continue;
        for (size_t s2 = s1 + 1u; s2 < preeditLen_ && candCount_ < maxC && compoundCount_ < kMaxCompoundSlots; ++s2) {
          char p2[kMaxPreeditKeys + 1u]{};
          char p3[kMaxPreeditKeys + 1u]{};
          memcpy(p2, preedit_ + s1, s2 - s1);
          p2[s2 - s1] = '\0';
          memcpy(p3, preedit_ + s2, preeditLen_ - s2 + 1u);
          const char* c2[1]{};
          const char* c3[1]{};
          if (lookupWithDict(p2, c2, 1u) > 0u && lookupWithDict(p3, c3, 1u) > 0u && c2[0] && c3[0]) {
            char* slot = compoundBuf_[compoundCount_];
            const size_t l1 = strlen(c1[0]);
            const size_t l2 = strlen(c2[0]);
            const size_t l3 = strlen(c3[0]);
            if (l1 + l2 + l3 < sizeof(compoundBuf_[0])) {
              memcpy(slot, c1[0], l1);
              memcpy(slot + l1, c2[0], l2);
              memcpy(slot + l1 + l2, c3[0], l3 + 1u);
              ++compoundCount_;
              appendUniqueCand(slot, maxC);
            }
          }
        }
      }
    }

    promoteMru(preedit_);
    promoteContext();
  }

 public:
  static constexpr size_t kMaxMruEntries = 32u;
  struct MruEntry {
    char key[25]{};
    char word[16]{};
    uint16_t hits = 0u;
  };

  size_t exportMru(char* out, size_t maxLen) const {
    if (!out || maxLen == 0u) return 0u;
    size_t pos = 0u;
    for (size_t i = 0u; i < mruCount_; ++i) {
      if (mru_[i].key[0] == '\0' || mru_[i].word[0] == '\0') continue;
      int n = snprintf(out + pos, maxLen - pos, "%s\t%s\t%u\n",
                       mru_[i].key, mru_[i].word, static_cast<unsigned>(mru_[i].hits));
      if (n <= 0 || pos + static_cast<size_t>(n) >= maxLen) break;
      pos += static_cast<size_t>(n);
    }
    out[pos] = '\0';
    return pos;
  }

  void importMru(const char* data) {
    mruCount_ = 0u;
    if (!data) return;
    const char* p = data;
    while (*p && mruCount_ < kMaxMruEntries) {
      const char* nl = strchr(p, '\n');
      const size_t lineLen = nl ? static_cast<size_t>(nl - p) : strlen(p);
      if (lineLen > 0u) {
        char line[64]{};
        const size_t cp = (lineLen < sizeof(line) - 1u) ? lineLen : (sizeof(line) - 1u);
        memcpy(line, p, cp);
        char* t1 = strchr(line, '\t');
        char* t2 = t1 ? strchr(t1 + 1, '\t') : nullptr;
        if (t1 && t2) {
          *t1 = '\0';
          *t2 = '\0';
          char* hend = nullptr;
          const long hv = strtol(t2 + 1, &hend, 10);
          const bool hok = (hend != t2 + 1) && (*hend == '\0' || *hend == '\r') && hv > 0L;
          const unsigned h = hok ? static_cast<unsigned>(hv > 65000L ? 65000L : hv) : 0u;
          const size_t kl = strlen(line);
          if (line[0] && kl < sizeof(MruEntry::key) && (t1 + 1)[0] && h > 0u) {
            MruEntry& e = mru_[mruCount_++];
            memcpy(e.key, line, kl + 1u);
            const char* wsrc = t1 + 1;
            size_t wl = strlen(wsrc);
            if (wl >= sizeof(e.word)) {
              wl = sizeof(e.word) - 1u;
              while (wl > 0u && (static_cast<uint8_t>(wsrc[wl]) & 0xC0u) == 0x80u) --wl;
            }
            memcpy(e.word, wsrc, wl);
            e.word[wl] = '\0';
            e.hits = static_cast<uint16_t>(h > 65000u ? 65000u : h);
          }
        }
      }
      if (!nl) break;
      p = nl + 1;
    }
  }

  void recordMru(const char* key, const char* word) {
    if (!key || !key[0] || !word || !word[0]) return;
    if (strlen(key) >= sizeof(MruEntry::key)) return;
    const size_t wlen = strlen(word);
    if (wlen >= sizeof(MruEntry::word)) return;
    for (size_t i = 0u; i < mruCount_; ++i) {
      if (strcmp(mru_[i].key, key) == 0 && strcmp(mru_[i].word, word) == 0) {
        if (mru_[i].hits < 65000u) ++mru_[i].hits;
        if (i > 0u) {
          MruEntry cur = mru_[i];
          for (size_t j = i; j > 0u; --j) mru_[j] = mru_[j - 1u];
          mru_[0] = cur;
        }
        return;
      }
    }
    const size_t insLimit = (mruCount_ < kMaxMruEntries) ? mruCount_ : (kMaxMruEntries - 1u);
    for (size_t j = insLimit; j > 0u; --j) mru_[j] = mru_[j - 1u];
    if (mruCount_ < kMaxMruEntries) ++mruCount_;
    snprintf(mru_[0].key, sizeof(mru_[0].key), "%s", key);
    snprintf(mru_[0].word, sizeof(mru_[0].word), "%s", word);
    mru_[0].hits = 1u;
  }

 private:
  void promoteContext() {
    if (!ctxLearner_ || candCount_ <= 1u) return;
    size_t front = 0u;
    for (size_t c = 0u; c < candCount_ && front < candCount_; ++c) {
      if (candidates_[c] && ctxLearner_->containsWord(candidates_[c])) {
        if (c != front) {
          const char* tmp = candidates_[c];
          for (size_t s = c; s > front; --s) candidates_[s] = candidates_[s - 1u];
          candidates_[front] = tmp;
        }
        ++front;
      }
    }
  }

  void promoteMru(const char* key) {
    if (!key || !key[0] || candCount_ <= 1u || mruCount_ == 0u) return;
    size_t front = 0u;
    for (size_t m = 0u; m < mruCount_ && front < candCount_; ++m) {
      if (strcmp(mru_[m].key, key) != 0) continue;
      for (size_t c = front; c < candCount_; ++c) {
        if (candidates_[c] && strcmp(candidates_[c], mru_[m].word) == 0) {
          if (c != front) {
            const char* tmp = candidates_[c];
            for (size_t s = c; s > front; --s) candidates_[s] = candidates_[s - 1u];
            candidates_[front] = tmp;
          }
          ++front;
          break;
        }
      }
    }
  }

  void appendChar(char c) {
    const size_t cap = std::min(maxLength_, kMaxTextBytes - 1u);
    if (textLen_ + 1u <= cap) {
      text_[textLen_++] = c;
      text_[textLen_] = '\0';
    }
  }

  void appendUtf8(const char* s) {
    if (!s) return;
    const size_t cap = std::min(maxLength_, kMaxTextBytes - 1u);
    const size_t n = strlen(s);
    if (textLen_ + n <= cap) {
      memcpy(text_ + textLen_, s, n);
      textLen_ += n;
      text_[textLen_] = '\0';
    }
  }

  const ZhuyinDict* dict_ = nullptr;
  const taurus_viterbi::TaurusViterbiIme* viterbiIme_ = nullptr;
  GlyphFilterFn glyphFilter_ = nullptr;
  bool fuzzyToneEnabled_ = false;
  int maxCandBarSlots_ = 0;
  uint16_t replyHintUcs2_ = 0u;
  char viterbiCands_[kMaxCandidates][48]{};
  const taurus_phrase::SdPhraseStore* sdStore_ = nullptr;
  taurus_phrase::ContextLearner* ctxLearner_ = nullptr;
  BeepFn beepFn_ = nullptr;
  LayoutMetrics layout_{};
  Layer layer_ = Layer::Zhuyin;
  Layer lastTextLayer_ = Layer::Zhuyin;
  PortraitZhuyinStyle pStyle_ = PortraitZhuyinStyle::Full11Col;
  bool shift_ = false;
  InputType inputType_ = InputType::Text;
  bool passwordVisible_ = true;
  uint8_t symPage_ = 0u;
  size_t maxLength_ = kMaxTextBytes - 1u;
  bool fullKeyboardRedrawNeeded_ = true;
  int8_t activeGroupIdx_ = -1;
  char text_[kMaxTextBytes]{};
  size_t textLen_ = 0u;
  char preedit_[kMaxPreeditKeys + 1u]{};
  size_t preeditLen_ = 0u;
  const char* candidates_[kMaxCandidates]{};
  char candText_[kMaxCandidates][48]{};
  size_t candCount_ = 0u;
  size_t candPage_ = 0u;
  bool candExpanded_ = false;
  size_t candExpandPage_ = 0u;
  bool allowHandwriting_ = false;  // Disabled by default in public v2.9.33 release (WIP)
  bool hwFullscreen_ = false;
  sticky_perf::DirtyRectTracker dirty_{};
  static constexpr size_t kMaxCompoundSlots = 4u;
  char compoundBuf_[kMaxCompoundSlots][24]{};
  size_t compoundCount_ = 0u;
  MruEntry mru_[kMaxMruEntries]{};
  size_t mruCount_ = 0u;
};


// Unified Daqian (大千) key -> UTF-8 Bopomofo glyph lookup (shared across ota_0 / ota_1 / ota_2)
inline const char* daqianKeyToZhuyin(char k) {
  switch (k) {
    case '1': return "\xE3\x84\x85";  // ㄅ
    case 'q': return "\xE3\x84\x86";  // ㄆ
    case 'a': return "\xE3\x84\x87";  // ㄇ
    case 'z': return "\xE3\x84\x88";  // ㄈ
    case '2': return "\xE3\x84\x89";  // ㄉ
    case 'w': return "\xE3\x84\x8A";  // ㄊ
    case 's': return "\xE3\x84\x8B";  // ㄋ
    case 'x': return "\xE3\x84\x8C";  // ㄌ
    case 'e': return "\xE3\x84\x8D";  // ㄍ
    case 'd': return "\xE3\x84\x8E";  // ㄎ
    case 'c': return "\xE3\x84\x8F";  // ㄏ
    case 'r': return "\xE3\x84\x90";  // ㄐ
    case 'f': return "\xE3\x84\x91";  // ㄑ
    case 'v': return "\xE3\x84\x92";  // ㄒ
    case '5': return "\xE3\x84\x93";  // ㄓ
    case 't': return "\xE3\x84\x94";  // ㄔ
    case 'g': return "\xE3\x84\x95";  // ㄕ
    case 'b': return "\xE3\x84\x96";  // ㄖ
    case 'y': return "\xE3\x84\x97";  // ㄗ
    case 'h': return "\xE3\x84\x98";  // ㄘ
    case 'n': return "\xE3\x84\x99";  // ㄙ
    case 'u': return "\xE3\x84\xA7";  // ㄧ
    case 'j': return "\xE3\x84\xA8";  // ㄨ
    case 'm': return "\xE3\x84\xA9";  // ㄩ
    case '8': return "\xE3\x84\x9A";  // ㄚ
    case 'i': return "\xE3\x84\x9B";  // ㄛ
    case 'k': return "\xE3\x84\x9C";  // ㄜ
    case ',': return "\xE3\x84\x9D";  // ㄝ
    case '9': return "\xE3\x84\x9E";  // ㄞ
    case 'o': return "\xE3\x84\x9F";  // ㄟ
    case 'l': return "\xE3\x84\xA0";  // ㄠ
    case '.': return "\xE3\x84\xA1";  // ㄡ
    case '0': return "\xE3\x84\xA2";  // ㄢ
    case 'p': return "\xE3\x84\xA3";  // ㄣ
    case ';': return "\xE3\x84\xA4";  // ㄤ
    case '/': return "\xE3\x84\xA5";  // ㄥ
    case '-': return "\xE3\x84\xA6";  // ㄦ
    case '7': return "\xCB\x99";      // ˙
    case '6': return "\xCB\x8A";      // ˊ
    case '3': return "\xCB\x87";      // ˇ
    case '4': return "\xCB\x8B";      // ˋ
    default: return nullptr;
  }
}

// Unified Gboard-matched touch hit-test & key dispatch (shared across ota_0 / ota_1).
// Returns: 0 = stay open, 1 = commit/send, -1 = collapse/cancel.
inline bool hitTestKeyRect(const AdaptiveKeyboard& k, int tapX, int tapY,
                           int& rx, int& ry, int& rw, int& rh) {
  const auto& lm = k.layout();
  const auto g = computeGboardGeom(lm);
  const auto layer = k.layer();
  if (tapY >= g.actY && tapY < g.navY) {
    for (int i = 0; i < 6; ++i) {
      if (tapX < g.actX[i] + g.actW[i] || i == 5) {
        rx = g.actX[i]; ry = g.actY; rw = g.actW[i]; rh = g.actH;
        return true;
      }
    }
  }
  if (!k.isCandExpanded() && layer != Layer::Handwriting && tapY >= g.ky && tapY < g.actY) {
    const int numRows = (layer == Layer::Zhuyin) ? 4 : 3;
    int row = (tapY - g.ky) * numRows / std::max(1, g.gridH);
    if (row < 0) row = 0; else if (row >= numRows) row = numRows - 1;
    int cols = 10;
    if (layer == Layer::Symbols && (k.symPage() == 1u || k.symPage() == 2u)) cols = 10;
    else if (layer == Layer::English && row == 2) cols = 8;
    else {
      const char* rowStr = (layer == Layer::Zhuyin)
                               ? kSharedRowsZh[row]
                               : ((layer == Layer::English) ? kSharedRowsEn[row] : kSharedRowsSym1[row]);
      cols = static_cast<int>(strlen(rowStr));
    }
    int col = (tapX - g.kx) * cols / std::max(1, g.kw);
    if (col < 0) col = 0; else if (col >= cols) col = cols - 1;
    const int y0 = g.ky + (row * g.gridH) / numRows;
    const int y1 = g.ky + ((row + 1) * g.gridH) / numRows;
    const int x0 = g.kx + (col * g.kw) / std::max(1, cols);
    const int x1 = g.kx + ((col + 1) * g.kw) / std::max(1, cols);
    rx = x0; ry = y0; rw = std::max(1, x1 - x0); rh = std::max(1, y1 - y0);
    return true;
  }
  return false;
}

inline int handleUnifiedTouch(AdaptiveKeyboard& k, int8_t& activeGroup,
                              int tapX, int tapY, int cw, int ch,
                              sticky_handwriting::StrokePad* hwPad = nullptr,
                              bool confirmOnly = false) {
  (void)activeGroup;
  k.setOrientation(static_cast<int16_t>(cw), static_cast<int16_t>(ch));
  const auto& lm = k.layout();
  const auto g = computeGboardGeom(lm);
  const auto layer = k.layer();

  // Shared candidate bar expand-toggle width (kept in sync between touch hit-test and renderer).
  constexpr int kCandExpandButtonW = 56;

  // 1. Candidate bar (Handwriting candidates OR Zhuyin candidates + far-right '∨'/'∧' expand toggle)
  if (tapY >= lm.candidateBarRect.y && tapY < lm.candidateBarRect.y + lm.candidateBarRect.h &&
      tapX >= lm.candidateBarRect.x && tapX < lm.candidateBarRect.x + lm.candidateBarRect.w) {
    const int relX = tapX - lm.candidateBarRect.x;
    if (layer == Layer::Handwriting && hwPad && hwPad->candidateCount() > 0u) {
      const int slots = std::max<int>(1, static_cast<int>(k.effectiveCandSlots()));
      const int barW = std::max(1, static_cast<int>(lm.candidateBarRect.w));
      const int idx = ((relX + 1) * slots - 1) / barW;
      if (idx >= 0 && static_cast<size_t>(idx) < hwPad->candidateCount()) {
        k.appendSymbolUtf8(hwPad->candidate(static_cast<size_t>(idx)));
        hwPad->clear();
      }
      return 0;
    }
    const size_t cnt = k.candidateCount();
    if (cnt > 0u) {
      const int expW = kCandExpandButtonW;
      const int expX = lm.candidateBarRect.x + lm.candidateBarRect.w - expW;
      if (tapX >= expX) {
        k.toggleCandExpanded();
        return 0;
      }
      const int stripW = std::max(1, lm.candidateBarRect.w - expW);
      const int visN = static_cast<int>(k.visibleCandidateCount());
      const int slots = std::max<int>(1, static_cast<int>(k.effectiveCandSlots()));
      const int idx = ((relX + 1) * slots - 1) / stripW;
      if (idx >= 0 && idx < visN) {
        k.selectVisibleCandidate(static_cast<size_t>(idx));
      }
    }
    return 0;
  }

  // 2. Very bottom Gboard Navigation Strip: [∨ 收合/鍵盤]  ([◀ 1/N ▶] when expanded)  [🌐 注音/ABC/手寫/符號]
  if (tapY >= g.navY && tapY < g.navY + g.navH &&
      tapX >= g.kx && tapX < g.kx + g.kw) {
    if (tapX <= g.kx + g.navCollapseW) {
      if (k.isCandExpanded()) {
        k.setCandExpanded(false);
        return 0;
      }
      return -1;
    }
    if (tapX >= g.navLangX) {
      k.cycleLayer();
      return 0;
    }
    if (k.isCandExpanded() && k.candExpandPageCount() > 1u) {
      const int midX = g.kx + g.navCollapseW + (g.navLangX - (g.kx + g.navCollapseW)) / 2;
      if (tapX < midX) k.prevCandExpandPage();
      else k.nextCandExpandPage();
    }
    return 0;
  }

  // 3. Expanded Candidate Grid Overlay (covers keyboard rows + action row when open)
  if (k.isCandExpanded() && tapY >= g.ky && tapY < g.navY) {
    const int ovW = std::max(1, g.kw);
    const int ovH = std::max(1, g.navY - g.ky);
    if (tapX < g.kx || tapX >= g.kx + ovW) {
      return 0;
    }
    const int cols = lm.landscape ? 8 : 6;
    const int rows = 4;
    const int relX = tapX - g.kx;
    const int relY = tapY - g.ky;
    // Exact integer inverse of renderer bounds x0 = kx + (c * kw) / cols, y0 = ky + (r * ovH) / rows.
    const int col = std::min(cols - 1, std::max(0, ((relX + 1) * cols - 1) / ovW));
    const int row = std::min(rows - 1, std::max(0, ((relY + 1) * rows - 1) / ovH));
    const size_t base = k.candExpandPage() * static_cast<size_t>(rows * cols);
    const size_t idx = base + static_cast<size_t>(row * cols + col);
    if (idx < k.candidateCount()) {
      k.selectCandidate(idx);
    } else {
      k.setCandExpanded(false);
    }
    return 0;
  }

  // 4. Row 5 Gboard Main Action Row: [?123/ABC] [，/SymPg] [Space/注音/清除] [ㄦ/.] [⌫] [↵送出]
  if (tapY >= g.actY && tapY < g.navY) {
    if (tapX < g.kx || tapX >= g.kx + g.kw) return 0;
    int btnIdx = 5;
    for (int i = 0; i < 6; ++i) {
      if (tapX < g.actX[i] + g.actW[i]) {
        btnIdx = i;
        break;
      }
    }
    if (btnIdx == 0) {
      k.toggleSymbolsLayer();
    } else if (btnIdx == 1) {
      if (layer == Layer::Symbols) k.toggleSymPage();
      else if (layer == Layer::Handwriting) k.toggleHwFullscreen();
      else k.appendSymbolUtf8((layer == Layer::Zhuyin) ? "，" : ",");
    } else if (btnIdx == 2) {
      if (layer == Layer::Handwriting) {
        if (hwPad) hwPad->clear();
      } else {
        k.pressSpace();
      }
    } else if (btnIdx == 3) {
      if (layer == Layer::Zhuyin) k.pressKey('-');  // ㄦ
      else k.appendSymbolUtf8((layer == Layer::Symbols) ? "。" : ".");
    } else if (btnIdx == 4) {
      k.pressBackspace();
    } else {
      if (confirmOnly) {
        if (k.candidateCount() > 0u) {
          k.selectCandidate(0u);
        } else if (layer == Layer::Handwriting && hwPad && hwPad->candidateCount() > 0u) {
          k.appendSymbolUtf8(hwPad->candidate(0));
          hwPad->clear();
        } else {
          k.appendSymbolUtf8((layer == Layer::English) ? "." : "。");
        }
        return 0;
      }
      return 1;  // Far-right Confirm / Send (↵)
    }
    return 0;
  }

  // 5. Rows 1-4 Keyboard Grid
  if (tapY >= g.ky && tapY < g.actY) {
    if (layer == Layer::Handwriting) return 0;
    const int safeKw = std::max(1, g.kw);
    const int safeGridH = std::max(1, g.gridH);
    if (tapX < g.kx || tapX >= g.kx + safeKw) return 0;
    const int relX = tapX - g.kx;
    const int relY = tapY - g.ky;
    const int numRows = (layer == Layer::Zhuyin) ? 4 : 3;
    // Exact integer inverse of renderer bounds x0 = kx + (c * kw) / cols, y0 = ky + (r * gridH) / rows.
    int row = ((relY + 1) * numRows - 1) / safeGridH;
    if (row < 0) row = 0; else if (row >= numRows) row = numRows - 1;
    if (layer == Layer::Symbols && (k.symPage() == 1u || k.symPage() == 2u)) {
      int col = ((relX + 1) * 10 - 1) / safeKw;
      if (col < 0) col = 0; else if (col > 9) col = 9;
      const char* const* tbl = (k.symPage() == 2u) ? kSharedSymZh : kSharedSym2;
      k.appendSymbolUtf8(tbl[row * 10 + col]);
      return 0;
    }
    if (layer == Layer::English && row == 2) {
      // Row 3 English: [⇧ Shift] + z x c v b n m (8 slots)
      int col = ((relX + 1) * 8 - 1) / safeKw;
      if (col < 0) col = 0; else if (col > 7) col = 7;
      if (col == 0) {
        k.setShift(!k.isShift());
        k.triggerBeep();
        return 0;
      }
      k.pressKey(kSharedRowsEn[2][col - 1]);
      if (k.isShift()) k.setShift(false);
      return 0;
    }
    const char* rowStr = (layer == Layer::Zhuyin)
                             ? kSharedRowsZh[row]
                             : ((layer == Layer::English) ? kSharedRowsEn[row] : kSharedRowsSym1[row]);
    const int cols = static_cast<int>(strlen(rowStr));
    int col = ((relX + 1) * std::max(1, cols) - 1) / safeKw;
    if (col < 0) col = 0; else if (col >= cols) col = cols - 1;
    if (col >= 0 && col < cols) {
      k.pressKey(rowStr[col]);
      if (layer == Layer::English && k.isShift()) k.setShift(false);
    }
  }
  return 0;
}


// Single-Source-of-Truth Gboard Renderer shared across ota_0, ota_1, and ota_2.
// UiT must provide:
//   fillRect(x, y, w, h, tone), drawRect(x, y, w, h, tone), drawLine(x0, y0, x1, y1, tone),
//   drawText(x, y, largeFont, tone, txt), drawCenteredText(cx, y, largeFont, tone, txt).
template <typename UiT>
inline void drawVectorChevron(UiT& ui, int cx, int cy, bool up, uint8_t tone) {
  const int dy = up ? 4 : -4;
  ui.drawLine(cx - 6, cy + dy, cx, cy - dy, tone);
  ui.drawLine(cx, cy - dy, cx + 6, cy + dy, tone);
  ui.drawLine(cx - 6, cy + dy + 1, cx, cy - dy + 1, tone);
  ui.drawLine(cx, cy - dy + 1, cx + 6, cy + dy + 1, tone);
}

template <typename UiT>
inline void drawVectorNextArrow(UiT& ui, int cx, int cy, uint8_t tone) {
  // Crisp solid right-pointing triangle (replaces U+25B6 ▶ which is absent in FONT_M20)
  for (int col = 0; col <= 8; ++col) {
    const int half = 8 - col;
    ui.fillRect(cx - 4 + col, cy - half, 1, half * 2 + 1, tone);
  }
}

template <typename UiT>
inline void drawVectorShift(UiT& ui, int cx, int cy, uint8_t tone) {
  // Crisp vector Shift arrow (⇧) centered at (cx, cy)
  ui.drawLine(cx, cy - 9, cx - 9, cy + 1, tone);
  ui.drawLine(cx, cy - 9, cx + 9, cy + 1, tone);
  ui.drawLine(cx, cy - 8, cx - 8, cy + 1, tone);
  ui.drawLine(cx, cy - 8, cx + 8, cy + 1, tone);
  ui.drawLine(cx - 9, cy + 1, cx - 4, cy + 1, tone);
  ui.drawLine(cx + 4, cy + 1, cx + 9, cy + 1, tone);
  ui.drawLine(cx - 4, cy + 1, cx - 4, cy + 9, tone);
  ui.drawLine(cx + 4, cy + 1, cx + 4, cy + 9, tone);
  ui.drawLine(cx - 4, cy + 9, cx + 4, cy + 9, tone);
}

template <typename UiT>
inline void drawVectorBackspace(UiT& ui, int cx, int cy, uint8_t tone) {
  // Pentagonal backspace outline + X inside
  ui.drawLine(cx - 12, cy, cx - 4, cy - 8, tone);
  ui.drawLine(cx - 12, cy + 1, cx - 4, cy - 7, tone);
  ui.drawLine(cx - 12, cy, cx - 4, cy + 8, tone);
  ui.drawLine(cx - 12, cy + 1, cx - 4, cy + 9, tone);
  ui.fillRect(cx - 4, cy - 8, 17, 2, tone);
  ui.fillRect(cx - 4, cy + 7, 17, 2, tone);
  ui.fillRect(cx + 12, cy - 8, 2, 17, tone);
  ui.drawLine(cx + 1, cy - 3, cx + 7, cy + 3, tone);
  ui.drawLine(cx + 2, cy - 3, cx + 8, cy + 3, tone);
  ui.drawLine(cx + 7, cy - 3, cx + 1, cy + 3, tone);
  ui.drawLine(cx + 8, cy - 3, cx + 2, cy + 3, tone);
}

template <typename UiT>
inline void drawVectorCheck(UiT& ui, int cx, int cy, uint8_t tone) {
  ui.drawLine(cx - 8, cy, cx - 2, cy + 6, tone);
  ui.drawLine(cx - 8, cy + 1, cx - 2, cy + 7, tone);
  ui.drawLine(cx - 2, cy + 6, cx + 9, cy - 6, tone);
  ui.drawLine(cx - 2, cy + 7, cx + 9, cy - 5, tone);
}

template <typename UiT>
inline void drawVectorGlobe(UiT& ui, int cx, int cy, int r, uint8_t tone) {
  static constexpr int kCos12[13] = {100, 87, 50, 0, -50, -87, -100, -87, -50, 0, 50, 87, 100};
  static constexpr int kSin12[13] = {0, 50, 87, 100, 87, 50, 0, -50, -87, -100, -87, -50, 0};
  for (int i = 0; i < 12; ++i) {
    int x0 = cx + (r * kCos12[i]) / 100;
    int y0 = cy + (r * kSin12[i]) / 100;
    int x1 = cx + (r * kCos12[i + 1]) / 100;
    int y1 = cy + (r * kSin12[i + 1]) / 100;
    ui.drawLine(x0, y0, x1, y1, tone);
  }
  ui.drawLine(cx - r, cy, cx + r, cy, tone);
  ui.drawLine(cx, cy - r, cx, cy + r, tone);
  int rx = (r * 45) / 100;
  int ry = (r * 85) / 100;
  ui.drawLine(cx, cy - r, cx - rx, cy - ry / 2, tone);
  ui.drawLine(cx - rx, cy - ry / 2, cx - rx, cy + ry / 2, tone);
  ui.drawLine(cx - rx, cy + ry / 2, cx, cy + r, tone);
  ui.drawLine(cx, cy - r, cx + rx, cy - ry / 2, tone);
  ui.drawLine(cx + rx, cy - ry / 2, cx + rx, cy + ry / 2, tone);
  ui.drawLine(cx + rx, cy + ry / 2, cx, cy + r, tone);
}

template <typename UiT>
inline void drawGboardKeyboard(UiT& ui, const AdaptiveKeyboard& k, bool isEn,
                               const char* sendLbl,
                               const sticky_handwriting::StrokePad* hwPad = nullptr,
                               bool skipCandidateBar = false,
                               bool confirmOnly = false,
                               const sticky_perf::DirtyRect* pressedRect = nullptr) {
  auto isPressed = [&](int x, int y, int w, int h) -> bool {
    if (!pressedRect || !pressedRect->valid || pressedRect->w <= 0 || pressedRect->h <= 0) return false;
    const int cx = pressedRect->x + pressedRect->w / 2;
    const int cy = pressedRect->y + pressedRect->h / 2;
    return cx >= x && cx < x + w && cy >= y && cy < y + h;
  };
  const auto& lm = k.layout();
  const auto g = computeGboardGeom(lm);
  const auto layer = k.layer();
  const auto& cr = lm.candidateBarRect;

  // 1. Candidate Bar (with vector '∨'/'∧' expand toggle on far right)
  if (!skipCandidateBar) {
    ui.fillRect(0, cr.y, lm.screenW, cr.h, sticky_ui_theme::G0);
    ui.fillRect(0, cr.y + cr.h - 1, lm.screenW, 1, sticky_ui_theme::G3);
    if (layer == Layer::Handwriting && hwPad && hwPad->candidateCount() > 0u) {
      const int slots = std::max<int>(1, static_cast<int>(k.effectiveCandSlots()));
      const size_t showN = std::min(hwPad->candidateCount(), static_cast<size_t>(slots));
      for (size_t i = 0u; i < showN; ++i) {
        const int x0 = cr.x + (static_cast<int>(i) * cr.w) / slots;
        const int x1 = cr.x + (static_cast<int>(i + 1u) * cr.w) / slots;
        const int sw = std::max(1, x1 - x0);
        if (i > 0u) ui.fillRect(x0, cr.y + 10, 1, cr.h - 20, sticky_ui_theme::G3);
        ui.drawCenteredText(x0 + sw / 2, cr.y + (cr.h - 28) / 2, true, sticky_ui_theme::G3, hwPad->candidate(i));
      }
    } else if (k.candidateCount() > 0u) {
      constexpr int kCandExpandButtonW = 56;
      const int expW = kCandExpandButtonW;
      const int expX = cr.x + cr.w - expW;
      const int stripW = std::max(1, cr.w - expW);
      const size_t showN = k.visibleCandidateCount();
      const int slots = std::max<int>(1, static_cast<int>(k.effectiveCandSlots()));
      for (size_t i = 0u; i < showN; ++i) {
        const int x0 = cr.x + (static_cast<int>(i) * stripW) / slots;
        const int x1 = cr.x + (static_cast<int>(i + 1u) * stripW) / slots;
        const int sw = std::max(1, x1 - x0);
        if (i > 0u) ui.fillRect(x0, cr.y + 10, 1, cr.h - 20, sticky_ui_theme::G3);
        const char* cand = k.visibleCandidate(i);
        if (cand) {
          if (strcmp(cand, "▶") == 0) {
            drawVectorNextArrow(ui, x0 + sw / 2, cr.y + cr.h / 2, sticky_ui_theme::G3);
          } else {
            ui.drawCenteredText(x0 + sw / 2, cr.y + (cr.h - 28) / 2, true, sticky_ui_theme::G3, cand);
          }
          if (i == 0u && k.candidatePage() == 0u && layer == Layer::Zhuyin) {
            ui.fillRect(x0 + 8, cr.y + cr.h - 8, std::max(8, sw - 16), 2, sticky_ui_theme::G3);
          }
        }
      }
      ui.fillRect(expX, cr.y, expW, cr.h - 1, sticky_ui_theme::G3);
      drawVectorChevron(ui, expX + expW / 2, cr.y + cr.h / 2 - (k.candidatePageCount() > 1u ? 6 : 0),
                        k.isCandExpanded(), sticky_ui_theme::G0);
      if (k.candidatePageCount() > 1u) {
        char pgMini[16];
        snprintf(pgMini, sizeof(pgMini), "%u/%u",
                 static_cast<unsigned>(k.candidatePage() + 1u),
                 static_cast<unsigned>(k.candidatePageCount()));
        ui.drawCenteredText(expX + expW / 2, cr.y + cr.h - 22, false, sticky_ui_theme::G0, pgMini);
      }
    } else {
      const char* hint = (layer == Layer::Zhuyin)
                             ? ""
                             : ((layer == Layer::English)
                                    ? (k.isShift() ? "ABC (SHIFT)" : "English")
                                    : ((layer == Layer::Handwriting)
                                           ? (isEn ? "Handwriting" : "手寫辨識")
                                           : (k.symPage() == 2u ? "標點符號" : (k.symPage() == 1u ? "#+=" : "123"))));
      if (hint[0]) {
        ui.drawText(cr.x + 10, cr.y + (cr.h - 22) / 2, false, sticky_ui_theme::FG_PRIMARY, hint);
      }
    }
  }

  // 2. Expanded Candidate Grid Overlay (covers Rows 1-4 + Row 5) OR Keys
  if (k.isCandExpanded()) {
    const int ovH = std::max(1, g.navY - g.ky);
    const int cols = lm.landscape ? 8 : 6;
    const int rows = 4;
    const size_t base = k.candExpandPage() * static_cast<size_t>(rows * cols);
    for (int r = 0; r < rows; ++r) {
      const int y0 = g.ky + (r * ovH) / rows;
      const int y1 = g.ky + ((r + 1) * ovH) / rows;
      const int rh = std::max(1, y1 - y0);
      for (int c = 0; c < cols; ++c) {
        const int x0 = g.kx + (c * g.kw) / cols;
        const int x1 = g.kx + ((c + 1) * g.kw) / cols;
        const int cw = std::max(1, x1 - x0);
        const size_t idx = base + static_cast<size_t>(r * cols + c);
        if (idx < k.candidateCount() && k.candidate(idx)) {
          ui.drawRect(x0 + 2, y0 + 2, cw - 4, rh - 4, sticky_ui_theme::G3);
          ui.drawCenteredText(x0 + cw / 2, y0 + (rh - 28) / 2, true, sticky_ui_theme::G3, k.candidate(idx));
        } else {
          ui.drawRect(x0 + 2, y0 + 2, cw - 4, rh - 4, sticky_ui_theme::GRID_LINE_FAST);
        }
      }
    }
  } else {
    if (layer == Layer::Handwriting) {
      ui.drawRect(g.kx + 2, g.ky + 2, g.kw - 4, g.gridH - 4, sticky_ui_theme::G3);
      if (!hwPad || hwPad->strokeCount() == 0u) {
        if (lm.landscape) {
          ui.drawCenteredText(g.kx + g.kw / 2, g.ky + g.gridH / 2 - 12, false, sticky_ui_theme::FG_PRIMARY,
                              isEn ? "Write here (Auto: 0-9/A-Z Offline, CJK Online)" : "手寫區（自動分流：英數離線 / 國字連網）");
        } else {
          ui.drawCenteredText(g.kx + g.kw / 2, g.ky + g.gridH / 2 - 24, false, sticky_ui_theme::FG_PRIMARY,
                              isEn ? "Write here" : "手寫辨識區");
          ui.drawCenteredText(g.kx + g.kw / 2, g.ky + g.gridH / 2 + 4, false, sticky_ui_theme::FG_PRIMARY,
                              isEn ? "0-9/A-Z Offline · CJK Online" : "英數離線 · 國字連網");
        }
      } else {
        for (uint8_t si = 0u; si < hwPad->strokeCount(); ++si) {
          const auto& st = hwPad->stroke(si);
          for (uint8_t pi = 1u; pi < st.count; ++pi) {
            ui.drawLine(st.pts[pi - 1u].x, st.pts[pi - 1u].y, st.pts[pi].x, st.pts[pi].y, sticky_ui_theme::G3);
            ui.drawLine(st.pts[pi - 1u].x + 1, st.pts[pi - 1u].y, st.pts[pi].x + 1, st.pts[pi].y, sticky_ui_theme::G3);
          }
        }
      }
    } else {
      const int rows = (layer == Layer::Zhuyin) ? 4 : 3;
      for (int r = 0; r < rows; ++r) {
        const int y0 = g.ky + (r * g.gridH) / rows;
        const int y1 = g.ky + ((r + 1) * g.gridH) / rows;
        const int rh = std::max(1, y1 - y0);
        ui.fillRect(g.kx + 4, y1 - 1, g.kw - 8, 1, sticky_ui_theme::G3);
        if (layer == Layer::Symbols && (k.symPage() == 1u || k.symPage() == 2u)) {
          const char* const* tbl = (k.symPage() == 2u) ? kSharedSymZh : kSharedSym2;
          for (int c = 0; c < 10; ++c) {
            const int x0 = g.kx + (c * g.kw) / 10;
            const int x1 = g.kx + ((c + 1) * g.kw) / 10;
            const int cw = std::max(1, x1 - x0);
            const bool inv = isPressed(x0, y0, cw, rh);
            if (inv) ui.fillRect(x0 + 1, y0 + 1, cw - 2, rh - 2, sticky_ui_theme::G3);
            else if (c > 0) ui.fillRect(x0, y0 + (rh - 18) / 2, 1, 18, sticky_ui_theme::G3);
            ui.drawCenteredText(x0 + cw / 2, y0 + (rh - 28) / 2, true,
                                inv ? sticky_ui_theme::G0 : sticky_ui_theme::G3, tbl[r * 10 + c]);
          }
        } else if (layer == Layer::English && r == 2) {
          for (int c = 0; c < 8; ++c) {
            const int x0 = g.kx + (c * g.kw) / 8;
            const int x1 = g.kx + ((c + 1) * g.kw) / 8;
            const int cw = std::max(1, x1 - x0);
            if (c == 0) {
              if (k.isShift()) ui.fillRect(x0 + 2, y0 + 2, cw - 4, rh - 5, sticky_ui_theme::G3);
              drawVectorShift(ui, x0 + cw / 2, y0 + rh / 2,
                              k.isShift() ? sticky_ui_theme::G0 : sticky_ui_theme::G3);
            } else {
              const bool inv = isPressed(x0, y0, cw, rh);
              if (inv) ui.fillRect(x0 + 1, y0 + 1, cw - 2, rh - 2, sticky_ui_theme::G3);
              else ui.fillRect(x0, y0 + (rh - 18) / 2, 1, 18, sticky_ui_theme::G3);
              char chKey = kSharedRowsEn[2][c - 1];
              if (k.isShift() && chKey >= 'a' && chKey <= 'z') chKey = static_cast<char>(chKey - 32);
              char kbuf[2] = {chKey, '\0'};
              ui.drawCenteredText(x0 + cw / 2, y0 + (rh - 28) / 2, true,
                                  inv ? sticky_ui_theme::G0 : sticky_ui_theme::G3, kbuf);
            }
          }
        } else {
          const char* rowStr = (layer == Layer::Zhuyin)
                                   ? kSharedRowsZh[r]
                                   : ((layer == Layer::English) ? kSharedRowsEn[r] : kSharedRowsSym1[r]);
          const int cols = static_cast<int>(strlen(rowStr));
          for (int c = 0; c < cols; ++c) {
            const int x0 = g.kx + (c * g.kw) / std::max(1, cols);
            const int x1 = g.kx + ((c + 1) * g.kw) / std::max(1, cols);
            const int cw = std::max(1, x1 - x0);
            const bool inv = isPressed(x0, y0, cw, rh);
            if (inv) ui.fillRect(x0 + 1, y0 + 1, cw - 2, rh - 2, sticky_ui_theme::G3);
            else if (c > 0) ui.fillRect(x0, y0 + (rh - 18) / 2, 1, 18, sticky_ui_theme::G3);
            char chKey = rowStr[c];
            if (layer == Layer::English && k.isShift() && chKey >= 'a' && chKey <= 'z') {
              chKey = static_cast<char>(chKey - 32);
            }
            const char* zh = (layer == Layer::Zhuyin) ? daqianKeyToZhuyin(chKey) : nullptr;
            char kbuf[2] = {chKey, '\0'};
            ui.drawCenteredText(x0 + cw / 2, y0 + (rh - 28) / 2, true,
                                inv ? sticky_ui_theme::G0 : sticky_ui_theme::G3, zh ? zh : kbuf);
          }
        }
      }
    }

    // 3. Row 5 Gboard Main Action Row: [?123/ABC] [，/SymPg] [注音/空白/清除] [ㄦ/。] [<-] [送出]
    const char* a0 = (layer == Layer::Symbols) ? "ABC" : "?123";
    const char* a1 = (layer == Layer::Symbols)
                         ? (k.symPage() == 0u ? "#+=" : (k.symPage() == 1u ? "標點" : "123"))
                         : ((layer == Layer::Handwriting)
                                ? (k.isHwFullscreen() ? (isEn ? "Min" : "縮小") : (isEn ? "Full" : "全屏"))
                                : ((layer == Layer::Zhuyin) ? "，" : ","));
    const char* a2 = (layer == Layer::Handwriting)
                         ? (isEn ? "Clear" : "清除")
                         : ((layer == Layer::Zhuyin) ? "注音" : (isEn ? "Space" : "空白"));
    const char* a3 = (layer == Layer::Zhuyin) ? "ㄦ" : ((layer == Layer::Symbols) ? "。" : ".");
    const bool hasPendingPick = (k.preedit()[0] != '\0') || (k.candidateCount() > 0u) ||
                                (layer == Layer::Handwriting && hwPad && hwPad->candidateCount() > 0u);
    const char* a5 = confirmOnly
                         ? (hasPendingPick ? (isEn ? "OK" : "確認") : ((layer == Layer::English) ? "." : "。"))
                         : ((sendLbl && sendLbl[0]) ? sendLbl : (isEn ? "Send" : "送出"));
    const char* acts[6] = {a0, a1, a2, a3, "<-", a5};
    const int actTxtY = g.actY + (g.actH - 22) / 2;
    ui.fillRect(0, g.actY + g.actH - 1, lm.screenW, 1, sticky_ui_theme::G3);
    for (int i = 0; i < 6; ++i) {
      const bool isSolidSend = (i == 5 && !confirmOnly);
      const bool inv = isSolidSend || isPressed(g.actX[i], g.actY, g.actW[i], g.actH);
      const uint8_t fg = inv ? sticky_ui_theme::G0 : sticky_ui_theme::G3;
      const int cx = g.actX[i] + g.actW[i] / 2;
      const int cy = g.actY + g.actH / 2;
      if (inv) {
        ui.fillRect(g.actX[i] + 2, g.actY + 3, g.actW[i] - 4, g.actH - 8, sticky_ui_theme::G3);
      } else if (i > 0) {
        ui.fillRect(g.actX[i], g.actY + 10, 1, g.actH - 20, sticky_ui_theme::G3);
      }
      if (i == 4) {
        drawVectorBackspace(ui, cx, cy, fg);
      } else if (i == 5 && confirmOnly) {
        if (hasPendingPick) {
          if (!inv) ui.drawRect(g.actX[i] + 6, g.actY + 5, g.actW[i] - 12, g.actH - 10, sticky_ui_theme::G3);
          drawVectorCheck(ui, cx, cy, fg);
        } else {
          ui.drawCenteredText(cx, actTxtY, true, fg, (layer == Layer::English) ? "." : "。");
        }
      } else {
        ui.drawCenteredText(cx, actTxtY, false, fg, acts[i]);
      }
    }
  }

  // 4. Row 6 Very Bottom Navigation Strip: [∨ icon]  ([< 1/N >])  [🌐 + badge]
  const int navTxtY = g.navY + (g.navH - 22) / 2;
  drawVectorChevron(ui, g.kx + 28, g.navY + g.navH / 2, k.isCandExpanded(), sticky_ui_theme::G3);

  if (k.isCandExpanded() && k.candExpandPageCount() > 1u) {
    const int gapX = g.kx + g.navCollapseW + 4;
    const int gapW = std::max(1, g.navLangX - gapX - 4);
    char pgBuf[24];
    snprintf(pgBuf, sizeof(pgBuf), "< %u/%u >",
             static_cast<unsigned>(k.candExpandPage() + 1u),
             static_cast<unsigned>(k.candExpandPageCount()));
    ui.drawCenteredText(gapX + gapW / 2, navTxtY, false, sticky_ui_theme::G3, pgBuf);
  }

  drawVectorGlobe(ui, g.navLangX + g.navLangW / 2 - 18, g.navY + g.navH / 2, 8, sticky_ui_theme::G3);
  const char* langLbl = (layer == Layer::Zhuyin)
                            ? "注"
                            : ((layer == Layer::English)
                                   ? "A"
                                   : ((layer == Layer::Symbols) ? "#" : "筆"));
  ui.drawCenteredText(g.navLangX + g.navLangW / 2 + 15, navTxtY, true, sticky_ui_theme::G3, langLbl);
}


inline ZhuyinDict& sharedZhuyinDict() {
  static ZhuyinDict dict;
  return dict;
}

}  // namespace sticky_keyboard
