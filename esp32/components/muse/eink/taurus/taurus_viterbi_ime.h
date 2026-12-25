#pragma once
// Shared PSRAM-resident McBopomofo-derived Viterbi + Bigram + Tone-less Zhuyin Engine (TME2).
// Shared across Muse (ota_0) and CrossPlay (ota_2) via SD card or internal 8MB 'storage' partition.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sticky_flash_assets.h"

#if defined(ESP_PLATFORM) && __has_include(<esp_heap_caps.h>)
#include <esp_heap_caps.h>
#define TME2_HAS_ESP_HEAP 1
#else
#define TME2_HAS_ESP_HEAP 0
#endif

namespace taurus_viterbi {

#pragma pack(push, 1)
struct Header {
  char magic[4];
  uint16_t version;
  uint16_t num_bases;
  uint32_t num_entries;
  uint32_t num_bigrams;
  uint32_t bases_off;
  uint32_t entries_off;
  uint32_t bigrams_off;
  uint32_t str_off;
};

struct BaseSylRec {
  uint16_t bid;
  uint8_t init_id;
  char dq[9];
};

struct PhraseEntryRec {
  uint16_t syls[5];
  uint8_t len;
  uint8_t score;
  uint32_t packed_off;
};

struct BigramRec {
  uint16_t prev_ucs2;
  uint16_t next_ucs2;
  uint16_t boost;
  uint16_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(Header) == 32, "TME2 Header must be 32 bytes");
static_assert(sizeof(BaseSylRec) == 12, "BaseSylRec must be 12 bytes");
static_assert(sizeof(PhraseEntryRec) == 16, "PhraseEntryRec must be 16 bytes");
static_assert(sizeof(BigramRec) == 8, "BigramRec must be 8 bytes");

inline uint8_t daqianTone(char c) {
  switch (c) {
    case ' ': return 1;
    case '6': return 2;
    case '3': return 3;
    case '4': return 4;
    case '7': return 5;
    default: return 0;
  }
}

// 1=Initial, 2=Medial, 3=Final, 4=Tone, 0=Other
inline uint8_t daqianGroup(char c) {
  if (daqianTone(c) != 0) return 4;
  switch (c) {
    case '1': case 'q': case 'a': case 'z':
    case '2': case 'w': case 's': case 'x':
    case 'e': case 'd': case 'c':
    case 'r': case 'f': case 'v':
    case '5': case 't': case 'g': case 'b':
    case 'y': case 'h': case 'n':
      return 1;
    case 'u': case 'j': case 'm':
      return 2;
    case '8': case 'i': case 'k': case ',':
    case '9': case 'o': case 'l': case '.':
    case '0': case 'p': case ';': case '/':
    case '-':
      return 3;
    default:
      return 0;
  }
}

// Extract first or last BMP codepoint (UCS-2) from UTF-8 string
inline uint16_t firstUtf8Ucs2(const char* s) {
  if (!s || !s[0]) return 0;
  uint8_t b0 = static_cast<uint8_t>(s[0]);
  if (b0 < 0x80u) return b0;
  if ((b0 & 0xE0u) == 0xC0u && s[1]) {
    return static_cast<uint16_t>(((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(s[1]) & 0x3Fu));
  }
  if ((b0 & 0xF0u) == 0xE0u && s[1] && s[2]) {
    return static_cast<uint16_t>(((b0 & 0x0Fu) << 12) |
                                 ((static_cast<uint8_t>(s[1]) & 0x3Fu) << 6) |
                                 (static_cast<uint8_t>(s[2]) & 0x3Fu));
  }
  return 0;
}

inline uint16_t lastUtf8Ucs2(const char* s, size_t len) {
  if (!s || len == 0) return 0;
  size_t i = len;
  while (i > 0 && (static_cast<uint8_t>(s[i - 1]) & 0xC0u) == 0x80u) --i;
  if (i > 0) --i;
  return firstUtf8Ucs2(s + i);
}

class TaurusViterbiIme {
 public:
  TaurusViterbiIme() = default;
  ~TaurusViterbiIme() { unload(); }

  bool isLoaded() const { return blob_ != nullptr && hdr_ != nullptr; }
  uint32_t entryCount() const { return hdr_ ? hdr_->num_entries : 0u; }

  void unload() {
    if (blob_) {
#if TME2_HAS_ESP_HEAP
      heap_caps_free(blob_);
#else
      std::free(blob_);
#endif
      blob_ = nullptr;
    }
    blobSize_ = 0;
    hdr_ = nullptr;
    bases_ = nullptr;
    entries_ = nullptr;
    bigrams_ = nullptr;
    strPool_ = nullptr;
    strPoolSize_ = 0;
    baseOrderCount_ = 0;
  }

  bool loadFromBuffer(const uint8_t* src, size_t len) {
    if (!src || len < sizeof(Header)) return false;
    const Header* h = reinterpret_cast<const Header*>(src);
    if (std::memcmp(h->magic, "TME2", 4) != 0 || h->version != 2) return false;
    if (h->str_off > len || h->bases_off > len || h->entries_off > len || h->bigrams_off > len) {
      return false;
    }
    unload();
    uint8_t* mem = allocPsram(len);
    if (!mem) return false;
    std::memcpy(mem, src, len);
    return attachOwnedBuffer(mem, len);
  }

  bool loadFromFile(const char* path) {
    if (!path) return false;
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    Header h{};
    if (std::fread(&h, 1, sizeof(h), f) != sizeof(h) ||
        std::memcmp(h.magic, "TME2", 4) != 0 || h.version != 2) {
      std::fclose(f);
      return false;
    }
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    if (sz <= static_cast<long>(sizeof(Header)) || sz > 3 * 1024 * 1024) {
      std::fclose(f);
      return false;
    }
    std::fseek(f, 0, SEEK_SET);
    uint8_t* mem = allocPsram(static_cast<size_t>(sz));
    if (!mem) {
      std::fclose(f);
      return false;
    }
    size_t got = std::fread(mem, 1, static_cast<size_t>(sz), f);
    std::fclose(f);
    if (got != static_cast<size_t>(sz)) {
      freePsram(mem);
      return false;
    }
    unload();
    if (!attachOwnedBuffer(mem, static_cast<size_t>(sz))) {
      unload();
      return false;
    }
    return true;
  }

  bool loadFromSharedFlash() {
    uint8_t* fsBuf = nullptr;
    size_t fsLen = 0;
    if (sticky_flash_assets::loadFileToPsram(sticky_flash_assets::kImePhraseDictPath, &fsBuf, &fsLen,
                                             sticky_flash_assets::kImePhraseDictSize)) {
      unload();
      if (attachOwnedBuffer(fsBuf, fsLen)) {
        return true;
      }
      unload();
    }
    Header h{};
    if (!sticky_flash_assets::readImePhraseDict(0, &h, sizeof(h))) return false;
    if (std::memcmp(h.magic, "TME2", 4) != 0 || h.version != 2) return false;
    if (h.str_off < h.bigrams_off || h.str_off >= sticky_flash_assets::kImePhraseDictSize) {
      return false;
    }
    uint64_t entriesEnd = static_cast<uint64_t>(h.entries_off) +
                          static_cast<uint64_t>(h.num_entries) * sizeof(PhraseEntryRec);
    if (h.entries_off > h.bigrams_off || entriesEnd > h.bigrams_off) {
      return false;
    }
    size_t maxStrEnd = 0;
    PhraseEntryRec chunk[64];
    uint32_t idx = 0;
    while (idx < h.num_entries) {
      uint32_t n = std::min<uint32_t>(64u, h.num_entries - idx);
      size_t off = static_cast<size_t>(h.entries_off) + static_cast<size_t>(idx) * sizeof(PhraseEntryRec);
      if (!sticky_flash_assets::readImePhraseDict(off, chunk, n * sizeof(PhraseEntryRec))) {
        return false;
      }
      for (uint32_t i = 0; i < n; ++i) {
        size_t sOff = static_cast<size_t>(chunk[i].packed_off & 0xFFFFFFu);
        size_t bLen = static_cast<size_t>((chunk[i].packed_off >> 24) & 0xFFu);
        size_t end = sOff + bLen + 1u;
        if (end > maxStrEnd) maxStrEnd = end;
      }
      idx += n;
    }
    size_t loadSz = static_cast<size_t>(h.str_off) + maxStrEnd;
    if (loadSz <= sizeof(Header) || loadSz > sticky_flash_assets::kImePhraseDictSize) {
      return false;
    }
    uint8_t* mem = allocPsram(loadSz);
    if (!mem) return false;
    if (!sticky_flash_assets::readImePhraseDict(0, mem, loadSz)) {
      freePsram(mem);
      return false;
    }
    unload();
    if (!attachOwnedBuffer(mem, loadSz)) {
      unload();
      return false;
    }
    return true;
  }

  bool loadFromSdOrStorage() {
    if (isLoaded()) return true;
    static constexpr const char* kSdPaths[] = {
        "/sdcard/sticky/taurus_ime_v2.bin",
        "/sdcard/taurus_ime_v2.bin",
    };
    for (const char* p : kSdPaths) {
      if (loadFromFile(p)) return true;
    }
    return loadFromSharedFlash();
  }

  uint16_t findBaseId(const char* dqToneless) const {
    if (!hdr_ || !bases_ || !dqToneless || !dqToneless[0]) return 0;
    if (baseOrderCount_ > 0) {
      uint16_t lo = 0, hi = baseOrderCount_;
      while (lo < hi) {
        uint16_t mid = static_cast<uint16_t>(lo + (hi - lo) / 2u);
        int cmp = std::strcmp(bases_[baseOrder_[mid]].dq, dqToneless);
        if (cmp < 0) lo = static_cast<uint16_t>(mid + 1u);
        else if (cmp > 0) hi = mid;
        else return bases_[baseOrder_[mid]].bid;
      }
      return 0;
    }
    for (uint16_t i = 0; i < hdr_->num_bases; ++i) {
      if (std::strcmp(bases_[i].dq, dqToneless) == 0) return bases_[i].bid;
    }
    return 0;
  }

  // Return byte offset in `dq` where the `skipSyls`-th syllable begins (or strlen(dq) if <= skipSyls).
  static size_t tailDaqianOffset(const char* dq, int skipSyls) {
    if (!dq || !dq[0] || skipSyls <= 0) return 0;
    int count = 0;
    int curLen = 0;
    uint8_t lastGrp = 0;
    size_t i = 0;
    for (; dq[i] != '\0'; ++i) {
      uint8_t grp = daqianGroup(dq[i]);
      if (grp == 0) continue;
      if (grp == 4) {
        if (curLen > 0) {
          ++count;
          curLen = 0;
          lastGrp = 0;
          if (count >= skipSyls) return i + 1;
        }
        continue;
      }
      if (curLen > 0 && grp <= lastGrp) {
        ++count;
        curLen = 0;
        lastGrp = 0;
        if (count >= skipSyls) return i;
      }
      ++curLen;
      lastGrp = grp;
    }
    return i;
  }

  // Split a Daqian string (with or without tones) into syllable codes: (base_id << 3) | tone (0=unspecified).
  // Returns number of syllables parsed.
  int splitDaqianToSyllables(const char* dq, uint16_t* outCodes, int maxSyls) const {
    if (!dq || !dq[0] || !outCodes || maxSyls <= 0) return 0;
    int count = 0;
    char cur[8]{};
    int curLen = 0;
    uint8_t lastGrp = 0;

    auto flushCur = [&](uint8_t tone) {
      if (curLen <= 0 || count >= maxSyls) return;
      cur[curLen] = '\0';
      uint16_t bid = findBaseId(cur);
      if (bid != 0) {
        outCodes[count++] = static_cast<uint16_t>((bid << 3) | (tone & 0x7u));
      }
      curLen = 0;
      lastGrp = 0;
    };

    for (size_t i = 0; dq[i] != '\0'; ++i) {
      char c = dq[i];
      uint8_t grp = daqianGroup(c);
      if (grp == 0) continue;
      if (grp == 4) {
        uint8_t t = daqianTone(c);
        flushCur(t);
        continue;
      }
      if (curLen > 0 && grp <= lastGrp) {
        flushCur(0);
      }
      if (curLen < 6) {
        cur[curLen++] = c;
        lastGrp = grp;
      }
    }
    flushCur(0);
    return count;
  }

  uint16_t lookupBigram(uint16_t prevUcs2, uint16_t nextUcs2) const {
    if (!hdr_ || !bigrams_ || prevUcs2 == 0 || nextUcs2 == 0 || hdr_->num_bigrams == 0) return 0;
    uint32_t lo = 0, hi = hdr_->num_bigrams;
    uint32_t key = (static_cast<uint32_t>(prevUcs2) << 16) | nextUcs2;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2u;
      uint32_t mk = (static_cast<uint32_t>(bigrams_[mid].prev_ucs2) << 16) | bigrams_[mid].next_ucs2;
      if (mk < key) lo = mid + 1u;
      else if (mk > key) hi = mid;
      else return bigrams_[mid].boost;
    }
    return 0;
  }

  using WordBoostFn = int32_t (*)(const char* word, void* ctx);

  // Decode full sentence using Viterbi DP over spans 1..5 syllables.
  bool decodeSentence(const uint16_t* sylCodes, int nSyls, uint16_t prevUcs2,
                      char* outUtf8, size_t outCap,
                      WordBoostFn boostFn = nullptr, void* boostCtx = nullptr) const {
    if (!isLoaded() || !sylCodes || nSyls <= 0 || !outUtf8 || outCap == 0) return false;
    static constexpr int kMaxN = 12;
    if (nSyls > kMaxN) nSyls = kMaxN;

    int32_t dpScore[kMaxN + 1];
    int8_t dpPrev[kMaxN + 1];
    int32_t dpEntryIdx[kMaxN + 1];
    uint16_t dpLastUcs2[kMaxN + 1];

    for (int i = 0; i <= nSyls; ++i) {
      dpScore[i] = -100000000;
      dpPrev[i] = -1;
      dpEntryIdx[i] = -1;
      dpLastUcs2[i] = 0;
    }
    dpScore[0] = 0;
    dpLastUcs2[0] = prevUcs2;

    for (int i = 0; i < nSyls; ++i) {
      if (dpScore[i] <= -90000000) continue;
      int maxSpan = std::min(5, nSyls - i);
      for (int span = 1; span <= maxSpan; ++span) {
        uint16_t bases[5]{};
        for (int k = 0; k < span; ++k) bases[k] = static_cast<uint16_t>(sylCodes[i + k] >> 3);

        uint32_t lo = 0, hi = 0;
        if (!findTonelessRange(bases, span, lo, hi)) continue;

        // Evaluate top candidates in [lo, hi) (widen span==1 for dense homophone groups)
        uint32_t scanCap = (span == 1) ? 96u : 48u;
        uint32_t limit = std::min(hi, lo + scanCap);
        int32_t bestSpanScore = -100000000;
        int32_t bestIdx = -1;
        uint16_t bestLast = 0;

        for (uint32_t idx = lo; idx < limit; ++idx) {
          const PhraseEntryRec& e = entries_[idx];
          int32_t sc = static_cast<int32_t>(e.score) * 10;
          // Multi-syllable phrase bonus
          if (span > 1) sc += (span - 1) * 420;

          // Tone matching bonus/penalty
          for (int k = 0; k < span; ++k) {
            uint8_t qt = static_cast<uint8_t>(sylCodes[i + k] & 0x7u);
            uint8_t et = static_cast<uint8_t>(e.syls[k] & 0x7u);
            if (qt != 0) {
              if (qt == et) sc += 260;
              else sc -= 320;
            }
          }

          // Context Bigram bonus from previous committed/decoded char
          const char* txt = entryText(e);
          uint16_t firstC = firstUtf8Ucs2(txt);
          if (dpLastUcs2[i] != 0 && firstC != 0) {
            uint16_t bg = lookupBigram(dpLastUcs2[i], firstC);
            if (bg > 0) sc += static_cast<int32_t>(bg) * 2;
          }
          if (boostFn && txt && txt[0]) {
            sc += boostFn(txt, boostCtx);
          }

          if (sc > bestSpanScore) {
            bestSpanScore = sc;
            bestIdx = static_cast<int32_t>(idx);
            uint32_t blen = (e.packed_off >> 24) & 0xFFu;
            bestLast = lastUtf8Ucs2(txt, blen);
          }
        }

        if (bestIdx >= 0) {
          int32_t candTotal = dpScore[i] + bestSpanScore;
          if (candTotal > dpScore[i + span]) {
            dpScore[i + span] = candTotal;
            dpPrev[i + span] = static_cast<int8_t>(i);
            dpEntryIdx[i + span] = bestIdx;
            dpLastUcs2[i + span] = bestLast;
          }
        }
      }
    }

    if (dpPrev[nSyls] < 0) return false;

    // Reconstruct path backwards
    int32_t segs[kMaxN]{};
    int segCount = 0;
    int cur = nSyls;
    while (cur > 0 && dpPrev[cur] >= 0) {
      segs[segCount++] = dpEntryIdx[cur];
      cur = dpPrev[cur];
    }
    if (cur != 0 || segCount == 0) return false;

    size_t pos = 0;
    for (int s = segCount - 1; s >= 0; --s) {
      const char* txt = entryText(entries_[segs[s]]);
      if (!txt || !txt[0]) continue;
      size_t slen = std::strlen(txt);
      if (pos + slen + 1 >= outCap) break;
      std::memcpy(outUtf8 + pos, txt, slen);
      pos += slen;
    }
    outUtf8[pos] = '\0';
    return pos > 0;
  }

  // Collect ranked candidates for current syllable buffer:
  // [0] = Viterbi full sentence (if nSyls >= 2), followed by full-span phrases & first/last-syllable homophones.
  int collectCandidates(const uint16_t* sylCodes, int nSyls, uint16_t prevUcs2,
                        char outCands[][48], int maxCands,
                        WordBoostFn boostFn = nullptr, void* boostCtx = nullptr) const {
    if (!isLoaded() || !sylCodes || !outCands || nSyls <= 0 || maxCands <= 0) return 0;
    int count = 0;

    auto copyUtf8Safe = [](char* dst, size_t cap, const char* src) {
      if (!dst || cap == 0) return;
      if (!src) { dst[0] = '\0'; return; }
      size_t n = std::strlen(src);
      if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (static_cast<uint8_t>(src[n]) & 0xC0u) == 0x80u) --n;
      }
      std::memcpy(dst, src, n);
      dst[n] = '\0';
    };

    auto addUnique = [&](const char* txt) {
      if (!txt || !txt[0] || count >= maxCands) return;
      char safe[48]{};
      copyUtf8Safe(safe, sizeof(safe), txt);
      if (!safe[0]) return;
      for (int i = 0; i < count; ++i) {
        if (std::strcmp(outCands[i], safe) == 0) return;
      }
      std::memcpy(outCands[count++], safe, std::strlen(safe) + 1);
    };

    // 1. Full sentence Viterbi result first when >= 2 syllables
    if (nSyls >= 2) {
      char sent[96]{};
      if (decodeSentence(sylCodes, nSyls, prevUcs2, sent, sizeof(sent), boostFn, boostCtx)) {
        addUnique(sent);
      }
    }

    // 2. Direct phrase/char matches from longest prefix down to 1 syllable
    struct ScoredCand {
      const char* txt;
      int32_t sc;
    };
    ScoredCand pool[48]{};
    int poolN = 0;

    int maxSpan = std::min(5, nSyls);
    for (int span = maxSpan; span >= 1; --span) {
      uint16_t bases[5]{};
      for (int k = 0; k < span; ++k) bases[k] = static_cast<uint16_t>(sylCodes[k] >> 3);
      uint32_t lo = 0, hi = 0;
      if (!findTonelessRange(bases, span, lo, hi)) continue;

      uint32_t scanCap = (span == 1) ? 96u : 48u;
      uint32_t limit = std::min(hi, lo + scanCap);
      for (uint32_t idx = lo; idx < limit; ++idx) {
        const PhraseEntryRec& e = entries_[idx];
        int32_t sc = static_cast<int32_t>(e.score) * 10 + (span - 1) * 450;
        for (int k = 0; k < span; ++k) {
          uint8_t qt = static_cast<uint8_t>(sylCodes[k] & 0x7u);
          uint8_t et = static_cast<uint8_t>(e.syls[k] & 0x7u);
          if (qt != 0) sc += (qt == et) ? 300 : -350;
        }
        const char* txt = entryText(e);
        if (!txt || !txt[0]) continue;
        if (prevUcs2 != 0) {
          uint16_t fc = firstUtf8Ucs2(txt);
          if (fc != 0) sc += static_cast<int32_t>(lookupBigram(prevUcs2, fc)) * 2;
        }
        if (boostFn) {
          sc += boostFn(txt, boostCtx);
        }
        bool dup = false;
        for (int p = 0; p < poolN; ++p) {
          if (std::strcmp(pool[p].txt, txt) == 0) {
            if (sc > pool[p].sc) pool[p].sc = sc;
            dup = true;
            break;
          }
        }
        if (dup) continue;
        if (poolN < 48) {
          pool[poolN++] = {txt, sc};
        } else {
          int minIdx = 0;
          for (int p = 1; p < 48; ++p) {
            if (pool[p].sc < pool[minIdx].sc) minIdx = p;
          }
          if (sc > pool[minIdx].sc) {
            pool[minIdx] = {txt, sc};
          }
        }
      }
    }

    std::sort(pool, pool + poolN, [](const ScoredCand& a, const ScoredCand& b) {
      return a.sc > b.sc;
    });
    for (int i = 0; i < poolN && count < maxCands; ++i) {
      addUnique(pool[i].txt);
    }
    return count;
  }

 private:
  static uint8_t* allocPsram(size_t bytes) {
#if TME2_HAS_ESP_HEAP
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    return static_cast<uint8_t*>(p);
#else
    return static_cast<uint8_t*>(std::malloc(bytes));
#endif
  }

  static void freePsram(void* p) {
#if TME2_HAS_ESP_HEAP
    heap_caps_free(p);
#else
    std::free(p);
#endif
  }

  bool attachOwnedBuffer(uint8_t* mem, size_t len) {
    blob_ = mem;
    blobSize_ = len;
    if (!mem || len < sizeof(Header)) return false;
    hdr_ = reinterpret_cast<const Header*>(blob_);
    if (std::memcmp(hdr_->magic, "TME2", 4) != 0 || hdr_->version != 2) return false;
    if (hdr_->bases_off >= len || hdr_->entries_off >= len ||
        hdr_->bigrams_off >= len || hdr_->str_off >= len) {
      hdr_ = nullptr;
      return false;
    }
    if (static_cast<size_t>(hdr_->num_bases) > (len - hdr_->bases_off) / sizeof(BaseSylRec) ||
        static_cast<size_t>(hdr_->num_entries) > (len - hdr_->entries_off) / sizeof(PhraseEntryRec) ||
        static_cast<size_t>(hdr_->num_bigrams) > (len - hdr_->bigrams_off) / sizeof(BigramRec)) {
      hdr_ = nullptr;
      return false;
    }
    size_t spSz = len - hdr_->str_off;
    const char* sp = reinterpret_cast<const char*>(blob_ + hdr_->str_off);
    if (spSz == 0 || sp[spSz - 1] != '\0') {
      hdr_ = nullptr;
      return false;
    }
    bases_ = reinterpret_cast<const BaseSylRec*>(blob_ + hdr_->bases_off);
    entries_ = reinterpret_cast<const PhraseEntryRec*>(blob_ + hdr_->entries_off);
    bigrams_ = reinterpret_cast<const BigramRec*>(blob_ + hdr_->bigrams_off);
    strPool_ = sp;
    strPoolSize_ = spSz;
    baseOrderCount_ = 0;
    if (hdr_->num_bases <= kMaxIndexedBases) {
      for (uint16_t i = 0; i < hdr_->num_bases; ++i) baseOrder_[i] = i;
      baseOrderCount_ = hdr_->num_bases;
      std::sort(baseOrder_, baseOrder_ + baseOrderCount_, [this](uint16_t a, uint16_t b) {
        return std::strcmp(bases_[a].dq, bases_[b].dq) < 0;
      });
    }
    return true;
  }

  const char* entryText(const PhraseEntryRec& e) const {
    uint32_t off = e.packed_off & 0xFFFFFFu;
    if (off >= strPoolSize_) return "";
    return strPool_ + off;
  }

  static int compareToneless(const PhraseEntryRec& e, const uint16_t* bases, int len) {
    int cmpLen = std::min(static_cast<int>(e.len), len);
    for (int i = 0; i < cmpLen; ++i) {
      uint16_t eb = static_cast<uint16_t>(e.syls[i] >> 3);
      if (eb < bases[i]) return -1;
      if (eb > bases[i]) return 1;
    }
    if (e.len < len) return -1;
    if (e.len > len) return 1;
    return 0;
  }

  bool findTonelessRange(const uint16_t* bases, int len, uint32_t& outLo, uint32_t& outHi) const {
    if (!hdr_ || hdr_->num_entries == 0 || len <= 0) return false;
    const PhraseEntryRec* entries = entries_;
    const uint32_t n = hdr_->num_entries;
    const uint16_t b0 = bases[0];
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
      uint32_t mid = lo + ((hi - lo) >> 1);
      const PhraseEntryRec& e = entries[mid];
      const uint16_t e0 = static_cast<uint16_t>(e.syls[0] >> 3);
      int cmp = (e0 != b0) ? ((e0 < b0) ? -1 : 1) : compareToneless(e, bases, len);
      if (cmp < 0) lo = mid + 1u;
      else hi = mid;
    }
    if (lo >= n || compareToneless(entries[lo], bases, len) != 0) {
      return false;
    }
    outLo = lo;
    // Galloping upper-bound from lo + 1u to avoid cold PSRAM jumps on small homophone groups.
    uint32_t rlo = lo + 1u;
    uint32_t rhi = n;
    uint32_t step = 1u;
    while (rlo < rhi) {
      const PhraseEntryRec& e = entries[rlo];
      const uint16_t e0 = static_cast<uint16_t>(e.syls[0] >> 3);
      int cmp = (e0 != b0) ? ((e0 < b0) ? -1 : 1) : compareToneless(e, bases, len);
      if (cmp > 0) {
        rhi = rlo;
        break;
      }
      uint32_t next = (rhi - rlo > step) ? (rlo + step) : rhi;
      rlo += 1u;
      if (next > rlo) {
        const PhraseEntryRec& en = entries[next - 1u];
        const uint16_t en0 = static_cast<uint16_t>(en.syls[0] >> 3);
        int cmpn = (en0 != b0) ? ((en0 < b0) ? -1 : 1) : compareToneless(en, bases, len);
        if (cmpn > 0) {
          rhi = next - 1u;
          break;
        }
        rlo = next;
      }
      if (step <= (rhi - rlo) / 2u) step <<= 1;
      else step = rhi - rlo;
    }
    while (rlo < rhi) {
      uint32_t mid = rlo + ((rhi - rlo) >> 1);
      const PhraseEntryRec& e = entries[mid];
      const uint16_t e0 = static_cast<uint16_t>(e.syls[0] >> 3);
      int cmp = (e0 != b0) ? ((e0 < b0) ? -1 : 1) : compareToneless(e, bases, len);
      if (cmp <= 0) rlo = mid + 1u;
      else rhi = mid;
    }
    outHi = rlo;
    return outHi > outLo;
  }

  uint8_t* blob_ = nullptr;
  size_t blobSize_ = 0;
  const Header* hdr_ = nullptr;
  const BaseSylRec* bases_ = nullptr;
  const PhraseEntryRec* entries_ = nullptr;
  const BigramRec* bigrams_ = nullptr;
  const char* strPool_ = nullptr;
  size_t strPoolSize_ = 0;
  static constexpr uint16_t kMaxIndexedBases = 512u;
  uint16_t baseOrder_[kMaxIndexedBases]{};
  uint16_t baseOrderCount_ = 0;
};

inline TaurusViterbiIme& sharedIme() {
  static TaurusViterbiIme inst;
  return inst;
}

}  // namespace taurus_viterbi
