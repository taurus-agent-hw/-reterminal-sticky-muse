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
  // Zero-memory branchless packed nibble table for '3'..'7' -> {3, 4, 0, 2, 5}
  const uint32_t idx = static_cast<uint32_t>(static_cast<uint8_t>(c) - static_cast<uint8_t>('3'));
  return (idx < 5u) ? static_cast<uint8_t>((0x52043u >> (idx << 2u)) & 0xFu) : 0u;
}

// 1=Initial, 2=Medial, 3=Final, 4=Tone, 0=Other
inline uint8_t daqianGroup(char c) {
  static constexpr uint8_t kLut[128] = {
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 3, 3, 3,
      3, 1, 1, 4, 4, 1, 4, 4, 3, 3, 0, 3, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 1, 1, 1, 1, 1, 1, 1, 1, 3, 2, 3, 3, 2, 1, 3,
      3, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
  };
  const uint8_t u = static_cast<uint8_t>(c);
  return (u < 128u) ? kLut[u] : 0u;
}

// Extract first or last BMP codepoint (UCS-2) from UTF-8 string
inline uint16_t firstUtf8Ucs2(const char* s) {
  if (!s || !s[0]) return 0;
  uint8_t b0 = static_cast<uint8_t>(s[0]);
  if ((b0 & 0xF0u) == 0xE0u && s[1] && s[2]) {
    return static_cast<uint16_t>(((b0 & 0x0Fu) << 12) |
                                 ((static_cast<uint8_t>(s[1]) & 0x3Fu) << 6) |
                                 (static_cast<uint8_t>(s[2]) & 0x3Fu));
  }
  if (b0 < 0x80u) return b0;
  if ((b0 & 0xE0u) == 0xC0u && s[1]) {
    return static_cast<uint16_t>(((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(s[1]) & 0x3Fu));
  }
  return 0;
}

inline uint16_t lastUtf8Ucs2(const char* s, size_t len) {
  if (!s || len == 0) return 0;
  if (len >= 3u) {
    const uint8_t b0 = static_cast<uint8_t>(s[len - 3u]);
    const uint8_t b1 = static_cast<uint8_t>(s[len - 2u]);
    const uint8_t b2 = static_cast<uint8_t>(s[len - 1u]);
    if ((b0 & 0xF0u) == 0xE0u && (b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
      return static_cast<uint16_t>(((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu));
    }
  }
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
    maxBigramBonus_ = 0;
    firstBaseReady_ = false;
    firstBaseLen1Ready_ = false;
  }

  bool loadFromBuffer(const uint8_t* src, size_t len) {
    if (!src || len < sizeof(Header)) return false;
    Header h{};
    std::memcpy(&h, src, sizeof(Header));
    if (!validateHeaderSections(h, len)) return false;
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
    if (std::fread(&h, 1, sizeof(h), f) != sizeof(h)) {
      std::fclose(f);
      return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
      std::fclose(f);
      return false;
    }
    long sz = std::ftell(f);
    if (sz <= static_cast<long>(sizeof(Header)) || sz > 3 * 1024 * 1024 ||
        !validateHeaderSections(h, static_cast<size_t>(sz)) ||
        std::fseek(f, 0, SEEK_SET) != 0) {
      std::fclose(f);
      return false;
    }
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
    return attachOwnedBuffer(mem, static_cast<size_t>(sz));
  }

  bool loadFromSharedFlash() {
    Header h{};
    if (!sticky_flash_assets::readImePhraseDict(0, &h, sizeof(h))) return false;
    if (!validateHeaderSections(h, sticky_flash_assets::kImePhraseDictSize)) {
      return false;
    }
    uint64_t maxStrEnd = 0;
    PhraseEntryRec chunk[64];
    uint32_t idx = 0;
    while (idx < h.num_entries) {
      uint32_t n = std::min<uint32_t>(64u, h.num_entries - idx);
      size_t off = static_cast<size_t>(h.entries_off) + static_cast<size_t>(idx) * sizeof(PhraseEntryRec);
      if (!sticky_flash_assets::readImePhraseDict(off, chunk, n * sizeof(PhraseEntryRec))) {
        return false;
      }
      for (uint32_t i = 0; i < n; ++i) {
        uint64_t sOff = static_cast<uint64_t>(chunk[i].packed_off & 0xFFFFFFu);
        uint64_t bLen = static_cast<uint64_t>((chunk[i].packed_off >> 24) & 0xFFu);
        uint64_t end = sOff + bLen + 1u;
        if (end > maxStrEnd) maxStrEnd = end;
      }
      idx += n;
    }
    uint64_t load64 = static_cast<uint64_t>(h.str_off) + maxStrEnd;
    if (load64 <= sizeof(Header) || load64 > sticky_flash_assets::kImePhraseDictSize) {
      return false;
    }
    size_t loadSz = static_cast<size_t>(load64);
    uint8_t* mem = allocPsram(loadSz);
    if (!mem) return false;
    if (!sticky_flash_assets::readImePhraseDict(0, mem, loadSz)) {
      freePsram(mem);
      return false;
    }
    return attachOwnedBuffer(mem, loadSz);
  }

  bool loadFromSdOrStorage() {
    if (isLoaded()) return true;
    if (loadFromSharedFlash()) return true;
    static constexpr const char* kSdPaths[] = {
        "/sdcard/sticky/taurus_ime_v2.bin",
        "/sdcard/taurus_ime_v2.bin",
    };
    for (const char* p : kSdPaths) {
      if (loadFromFile(p)) return true;
    }
    return false;
  }

  uint16_t findBaseId(const char* dqToneless) const {
    if (!hdr_ || !bases_ || !dqToneless || !dqToneless[0]) return 0;
    if (baseOrderCount_ == hdr_->num_bases && baseOrderCount_ > 0u) {
      const BaseSylRec* bases = bases_;
      const uint16_t* order = baseOrder_;
      const uint8_t d0 = static_cast<uint8_t>(dqToneless[0]);
      const uint8_t d1 = static_cast<uint8_t>(dqToneless[1]);
      const uint8_t d2 = (d1 != 0u) ? static_cast<uint8_t>(dqToneless[2]) : 0u;
      uint16_t lo = 0u, hi = baseOrderCount_;
      while (lo < hi) {
        uint16_t mid = static_cast<uint16_t>(lo + ((hi - lo) >> 1));
        const BaseSylRec& rec = bases[order[mid]];
        const uint8_t r0 = static_cast<uint8_t>(rec.dq[0]);
        int cmp;
        if (r0 != d0) {
          cmp = static_cast<int>(r0) - static_cast<int>(d0);
        } else {
          const uint8_t r1 = static_cast<uint8_t>(rec.dq[1]);
          if (r1 != d1) {
            cmp = static_cast<int>(r1) - static_cast<int>(d1);
          } else if (d1 == 0u) {
            return rec.bid;
          } else {
            const uint8_t r2 = static_cast<uint8_t>(rec.dq[2]);
            if (r2 != d2) cmp = static_cast<int>(r2) - static_cast<int>(d2);
            else if (d2 == 0u) return rec.bid;
            else cmp = std::strcmp(rec.dq + 3, dqToneless + 3);
          }
        }
        if (cmp < 0) lo = static_cast<uint16_t>(mid + 1u);
        else if (cmp > 0) hi = mid;
        else return rec.bid;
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
    if (!hdr_ || !bigrams_ || hdr_->num_bigrams == 0) return 0;
    if (prevUcs2 < 0x4E00u || prevUcs2 > 0x9FFFu || nextUcs2 < 0x4E00u || nextUcs2 > 0x9FFFu) return 0;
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

  // Precompute [outLo, outHi) slice in bigrams_ sharing prevUcs2 (avg ~8 entries vs 18,000).
  bool findBigramPrevRange(uint16_t prevUcs2, uint32_t& outLo, uint32_t& outHi) const {
    outLo = outHi = 0u;
    if (!hdr_ || !bigrams_ || hdr_->num_bigrams == 0u) return false;
    if (prevUcs2 < 0x4E00u || prevUcs2 > 0x9FFFu) return false;
    const BigramRec* bg = bigrams_;
    const uint32_t n = hdr_->num_bigrams;
    uint32_t lo = 0u, hi = n;
    while (lo < hi) {
      uint32_t mid = lo + ((hi - lo) >> 1);
      if (bg[mid].prev_ucs2 < prevUcs2) lo = mid + 1u;
      else hi = mid;
    }
    if (lo >= n || bg[lo].prev_ucs2 != prevUcs2) return false;
    outLo = lo;
    uint32_t rlo = lo + 1u;
    uint32_t rhi = n;
    uint32_t step = 1u;
    while (rlo < n && bg[rlo].prev_ucs2 == prevUcs2) {
      rlo = (step < n - rlo) ? (rlo + step) : n;
      step = (step < (1u << 12)) ? (step << 1u) : step;
    }
    if (rlo < n) rhi = rlo;
    uint32_t blo = lo + 1u;
    while (blo < rhi) {
      uint32_t mid = blo + ((rhi - blo) >> 1);
      if (bg[mid].prev_ucs2 <= prevUcs2) blo = mid + 1u;
      else rhi = mid;
    }
    outHi = blo;
    return outHi > outLo;
  }

  uint16_t lookupBigramInRange(uint32_t lo, uint32_t hi, uint16_t nextUcs2) const {
    if (nextUcs2 < 0x4E00u || nextUcs2 > 0x9FFFu) return 0u;
    const BigramRec* bg = bigrams_;
    if (hi - lo <= 16u) {
      for (uint32_t i = lo; i < hi; ++i) {
        const uint16_t mn = bg[i].next_ucs2;
        if (mn == nextUcs2) return bg[i].boost;
        if (mn > nextUcs2) return 0u;
      }
      return 0u;
    }
    while (lo < hi) {
      uint32_t mid = lo + ((hi - lo) >> 1);
      const uint16_t mn = bg[mid].next_ucs2;
      if (mn < nextUcs2) lo = mid + 1u;
      else if (mn > nextUcs2) hi = mid;
      else return bg[mid].boost;
    }
    return 0u;
  }

  // Decode full sentence using Viterbi DP over spans 1..5 syllables.
  bool decodeSentence(const uint16_t* sylCodes, int nSyls, uint16_t prevUcs2,
                      char* outUtf8, size_t outCap, bool fuzzyTone = false) const {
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
      const uint16_t prevChar = dpLastUcs2[i];
      uint32_t bgLo = 0u, bgHi = 0u;
      const bool hasBgRange = (prevChar != 0u) && findBigramPrevRange(prevChar, bgLo, bgHi);
      const int maxSpan = std::min(5, nSyls - i);
      uint16_t bases[5]{};
      uint8_t qTones[5]{};
      for (int k = 0; k < maxSpan; ++k) {
        const uint16_t code = sylCodes[i + k];
        bases[k] = static_cast<uint16_t>(code >> 3);
        qTones[k] = static_cast<uint8_t>(code & 0x7u);
      }
      for (int span = 1; span <= maxSpan; ++span) {
        uint32_t lo = 0, hi = 0;
        if (!findTonelessRange(bases, span, lo, hi)) continue;

        // Evaluate top candidates in [lo, hi) (widen span==1 for dense homophone groups)
        const uint32_t scanCap = (span == 1) ? 96u : 48u;
        const uint32_t limit = std::min(hi, lo + scanCap);
        int32_t bestSpanScore = -100000000;
        int32_t bestIdx = -1;
        const int32_t scoreMul = 10 * span;
        const int32_t baseSpanBonus =
            ((span > 1) ? (span - 1) * kSpanCohesionBonus : 0) +
            ((span >= 3) ? (span - 2) * kLongPhraseExtraBonus : 0);

        for (uint32_t idx = lo; idx < limit; ++idx) {
          const PhraseEntryRec& e = entries_[idx];
          // Scale phrase score by span (per-syllable log-prob parity) + multi-syllable cohesion bonus
          int32_t sc = static_cast<int32_t>(e.score) * scoreMul + baseSpanBonus;

          // Hard vs fuzzy tone-tier matching (P1-6)
          const int32_t wrongTonePen = fuzzyTone ? -300 : -2500;
          for (int k = 0; k < span; ++k) {
            const uint8_t qt = qTones[k];
            if (qt != 0u) {
              const uint8_t et = static_cast<uint8_t>(e.syls[k] & 0x7u);
              sc += (qt == et) ? 400 : wrongTonePen;
            }
          }
          // Demote ultra-rare single characters (score <= 20) behind everyday words
          if (span == 1 && e.score <= 20u) sc -= 400;

          // Exact branch-and-bound: skip entryText() & O(log N) bigram binary search when
          // even the maximum possible bigram bonus cannot beat bestSpanScore.
          if (hasBgRange && sc + maxBigramBonus_ > bestSpanScore) {
            const char* txt = entryText(e);
            uint16_t firstC = firstUtf8Ucs2(txt);
            if (firstC != 0) {
              uint16_t bg = lookupBigramInRange(bgLo, bgHi, firstC);
              if (bg > 0) sc += static_cast<int32_t>(bg) * 2;
            }
          }

          if (sc > bestSpanScore) {
            bestSpanScore = sc;
            bestIdx = static_cast<int32_t>(idx);
          }
        }

        if (bestIdx >= 0) {
          int32_t candTotal = dpScore[i] + bestSpanScore;
          if (candTotal > dpScore[i + span]) {
            const PhraseEntryRec& be = entries_[bestIdx];
            const char* btxt = entryText(be);
            const uint32_t blen = entryTextLen(be);
            dpScore[i + span] = candTotal;
            dpPrev[i + span] = static_cast<int8_t>(i);
            dpEntryIdx[i + span] = bestIdx;
            dpLastUcs2[i + span] = lastUtf8Ucs2(btxt, blen);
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
                        char outCands[][48], int maxCands, bool fuzzyTone = false) const {
    if (!isLoaded() || !sylCodes || nSyls <= 0 || maxCands <= 0) return 0;
    int count = 0;

    auto addUnique = [&](const char* txt) {
      if (!txt || !txt[0] || count >= maxCands) return;
      for (int i = 0; i < count; ++i) {
        if (std::strcmp(outCands[i], txt) == 0) return;
      }
      copyUtf8Bounded(outCands[count++], 48u, txt);
    };

    // 1. Full sentence Viterbi result first when >= 2 syllables
    if (nSyls >= 2) {
      char sent[96]{};
      if (decodeSentence(sylCodes, nSyls, prevUcs2, sent, sizeof(sent), fuzzyTone)) {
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
    int poolMinIdx = 0;
    int32_t poolMinSc = 0;

    uint32_t bgLo = 0u, bgHi = 0u;
    const bool hasBgRange = (prevUcs2 != 0u) && findBigramPrevRange(prevUcs2, bgLo, bgHi);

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
        int32_t sc = static_cast<int32_t>(e.score) * 10 * span + (span - 1) * kSpanCohesionBonus +
                     ((span >= 3) ? (span - 2) * kLongPhraseExtraBonus : 0);
        const int32_t wrongTonePen = fuzzyTone ? -300 : -2500;
        for (int k = 0; k < span; ++k) {
          uint8_t qt = static_cast<uint8_t>(sylCodes[k] & 0x7u);
          uint8_t et = static_cast<uint8_t>(e.syls[k] & 0x7u);
          if (qt != 0) sc += (qt == et) ? 400 : wrongTonePen;
        }
        // Demote ultra-rare single chars (score <= 20) to trailing candidate pages
        if (span == 1 && e.score <= 20u) sc -= 600;
        const char* txt = entryText(e);
        if (hasBgRange) {
          uint16_t fc = firstUtf8Ucs2(txt);
          if (fc != 0) sc += static_cast<int32_t>(lookupBigramInRange(bgLo, bgHi, fc)) * 2;
        }
        if (poolN < 48) {
          if (poolN == 0 || sc < poolMinSc) {
            poolMinIdx = poolN;
            poolMinSc = sc;
          }
          pool[poolN++] = {txt, sc};
        } else if (sc > poolMinSc) {
          pool[poolMinIdx] = {txt, sc};
          poolMinIdx = 0;
          poolMinSc = pool[0].sc;
          for (int p = 1; p < 48; ++p) {
            if (pool[p].sc < poolMinSc) {
              poolMinIdx = p;
              poolMinSc = pool[p].sc;
            }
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

  // Match multi-syllable phrases whose first `nSyls` syllables match `sylCodes`
  // and whose next syllable starts with the single trailing Zhuyin initial `trailInit`
  // (e.g. `ㄐㄧㄣㄒ` / "rupv" -> "進行", "進修", "金星", "盡興").
  int collectTrailingInitialCandidates(const uint16_t* sylCodes, int nSyls, char trailInit,
                                       uint16_t prevUcs2, char outCands[][48], int maxCands,
                                       bool fuzzyTone = false) const {
    if (!isLoaded() || !sylCodes || nSyls <= 0 || nSyls > 4 || maxCands <= 0) return 0;
    if (daqianGroup(trailInit) != 1u || !firstBaseReady_) return 0;

    const uint16_t b0 = static_cast<uint16_t>(sylCodes[0] >> 3);
    if (b0 >= kMaxIndexedBases) return 0;
    uint32_t lo = firstBaseLen1Ready_ ? firstBaseLen1Hi_[b0] : firstBaseLo_[b0];
    const uint32_t hi = firstBaseHi_[b0];
    if (lo >= hi) return 0;

    uint16_t qBases[4]{};
    uint8_t qTones[4]{};
    bool hasToneConstraint = false;
    for (int k = 0; k < nSyls; ++k) {
      qBases[k] = static_cast<uint16_t>(sylCodes[k] >> 3);
      qTones[k] = static_cast<uint8_t>(sylCodes[k] & 0x7u);
      if (qTones[k] != 0u) hasToneConstraint = true;
    }

    auto comparePrefixFrom1 = [](const PhraseEntryRec& e, const uint16_t* bases, int len) -> int {
      const int cmpLen = std::min(static_cast<int>(e.len), len);
      for (int i = 1; i < cmpLen; ++i) {
        const uint16_t eb = static_cast<uint16_t>(e.syls[i] >> 3);
        if (eb < bases[i]) return -1;
        if (eb > bases[i]) return 1;
      }
      return (static_cast<int>(e.len) < len) ? -1 : 0;
    };

    if (nSyls >= 2) {
      uint32_t sLo = lo;
      uint32_t sHi = hi;
      while (sLo < sHi) {
        const uint32_t mid = sLo + ((sHi - sLo) >> 1);
        if (comparePrefixFrom1(entries_[mid], qBases, nSyls) < 0) sLo = mid + 1u;
        else sHi = mid;
      }
      lo = sLo;
      if (lo >= hi) return 0;
    }

    const int targetLen = nSyls + 1;
    uint32_t bgLo = 0u, bgHi = 0u;
    const bool hasBgRange = (prevUcs2 != 0u) && findBigramPrevRange(prevUcs2, bgLo, bgHi);

    struct ScoredCand {
      const char* txt;
      int32_t sc;
    };
    static constexpr int kPoolCap = 24;
    ScoredCand pool[kPoolCap]{};
    int poolN = 0;
    int poolMinIdx = 0;
    int32_t poolMinSc = 0;

    for (uint32_t idx = lo; idx < hi; ++idx) {
      const PhraseEntryRec& e = entries_[idx];
      if (nSyls >= 2 && comparePrefixFrom1(e, qBases, nSyls) != 0) break;
      if (e.len != targetLen) continue;
      const uint16_t nextBid = static_cast<uint16_t>(e.syls[nSyls] >> 3);
      if (nextBid >= kMaxIndexedBases || baseFirstChar_[nextBid] != trailInit) continue;

      int32_t sc = static_cast<int32_t>(e.score) * 10 * targetLen;
      if (hasToneConstraint) {
        const int32_t wrongTonePen = fuzzyTone ? -300 : -2500;
        for (int k = 0; k < nSyls; ++k) {
          const uint8_t qt = qTones[k];
          if (qt != 0u) {
            const uint8_t et = static_cast<uint8_t>(e.syls[k] & 0x7u);
            sc += (qt == et) ? 400 : wrongTonePen;
          }
        }
      }
      if (poolN == kPoolCap && sc + (hasBgRange ? maxBigramBonus_ : 0) <= poolMinSc) continue;
      const char* txt = entryText(e);
      if (!txt || !txt[0]) continue;
      if (hasBgRange) {
        const uint16_t fc = firstUtf8Ucs2(txt);
        if (fc != 0u) sc += static_cast<int32_t>(lookupBigramInRange(bgLo, bgHi, fc)) * 2;
      }
      if (poolN < kPoolCap) {
        if (poolN == 0 || sc < poolMinSc) {
          poolMinIdx = poolN;
          poolMinSc = sc;
        }
        pool[poolN++] = {txt, sc};
      } else if (sc > poolMinSc) {
        pool[poolMinIdx] = {txt, sc};
        poolMinIdx = 0;
        poolMinSc = pool[0].sc;
        for (int p = 1; p < kPoolCap; ++p) {
          if (pool[p].sc < poolMinSc) {
            poolMinIdx = p;
            poolMinSc = pool[p].sc;
          }
        }
      }
    }

    std::sort(pool, pool + poolN, [](const ScoredCand& a, const ScoredCand& b) {
      return a.sc > b.sc;
    });
    int count = 0;
    for (int i = 0; i < poolN && count < maxCands; ++i) {
      bool dup = false;
      for (int j = 0; j < count; ++j) {
        if (std::strcmp(outCands[j], pool[i].txt) == 0) {
          dup = true;
          break;
        }
      }
      if (!dup) copyUtf8Bounded(outCands[count++], 48u, pool[i].txt);
    }
    return count;
  }

 private:
  static size_t copyUtf8Bounded(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0u) return 0u;
    if (!src) { dst[0] = '\0'; return 0u; }
    const size_t slen = std::strlen(src);
    size_t n = (slen < cap - 1u) ? slen : (cap - 1u);
    while (n > 0u && n < slen && (static_cast<uint8_t>(src[n]) & 0xC0u) == 0x80u) --n;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
    return n;
  }

  static bool validateHeaderSections(const Header& h, size_t maxBytes) {
    if (std::memcmp(h.magic, "TME2", 4) != 0 || h.version != 2u || maxBytes < sizeof(Header)) {
      return false;
    }
    const uint64_t uLen = static_cast<uint64_t>(maxBytes);
    const uint64_t basesEnd = static_cast<uint64_t>(h.bases_off) +
                              static_cast<uint64_t>(h.num_bases) * sizeof(BaseSylRec);
    const uint64_t entriesEnd = static_cast<uint64_t>(h.entries_off) +
                                static_cast<uint64_t>(h.num_entries) * sizeof(PhraseEntryRec);
    const uint64_t bigramsEnd = static_cast<uint64_t>(h.bigrams_off) +
                                static_cast<uint64_t>(h.num_bigrams) * sizeof(BigramRec);
    return h.bases_off >= sizeof(Header) && basesEnd <= h.entries_off &&
           h.entries_off >= sizeof(Header) && entriesEnd <= h.bigrams_off &&
           h.bigrams_off >= sizeof(Header) && bigramsEnd <= h.str_off &&
           static_cast<uint64_t>(h.str_off) <= uLen;
  }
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
    if (!mem || len < sizeof(Header)) {
      if (mem) freePsram(mem);
      return false;
    }
    Header hCopy{};
    std::memcpy(&hCopy, mem, sizeof(Header));
    if (!validateHeaderSections(hCopy, len)) {
      freePsram(mem);
      return false;
    }
    const BaseSylRec* bases = reinterpret_cast<const BaseSylRec*>(mem + hCopy.bases_off);
    for (uint16_t i = 0; i < hCopy.num_bases; ++i) {
      if (std::memchr(bases[i].dq, '\0', sizeof(bases[i].dq)) == nullptr) {
        freePsram(mem);
        return false;
      }
    }
    unload();
    blob_ = mem;
    blobSize_ = len;
    hdr_ = reinterpret_cast<const Header*>(blob_);
    bases_ = bases;
    entries_ = reinterpret_cast<const PhraseEntryRec*>(blob_ + hdr_->entries_off);
    bigrams_ = reinterpret_cast<const BigramRec*>(blob_ + hdr_->bigrams_off);
    strPool_ = reinterpret_cast<const char*>(blob_ + hdr_->str_off);
    strPoolSize_ = len - hdr_->str_off;
    std::memset(baseFirstChar_, 0, sizeof(baseFirstChar_));
    for (uint16_t i = 0; i < hdr_->num_bases; ++i) {
      if (bases_[i].bid < kMaxIndexedBases) baseFirstChar_[bases_[i].bid] = bases_[i].dq[0];
    }
    baseOrderCount_ = 0;
    if (hdr_->num_bases <= kMaxIndexedBases) {
      for (uint16_t i = 0; i < hdr_->num_bases; ++i) baseOrder_[i] = i;
      std::sort(baseOrder_, baseOrder_ + hdr_->num_bases, [this](uint16_t a, uint16_t b) {
        return std::strcmp(bases_[a].dq, bases_[b].dq) < 0;
      });
      baseOrderCount_ = hdr_->num_bases;
    }
    uint16_t maxBoost = 0u;
    if (hdr_->num_bigrams > 0u) {
      for (uint32_t i = 0; i < hdr_->num_bigrams; ++i) {
        if (bigrams_[i].boost > maxBoost) maxBoost = bigrams_[i].boost;
      }
    }
    maxBigramBonus_ = static_cast<int32_t>(maxBoost) * 2;
    firstBaseReady_ = false;
    if (hdr_->num_entries > 0u && hdr_->num_bases < kMaxIndexedBases) {
      std::memset(firstBaseLo_, 0, sizeof(firstBaseLo_));
      std::memset(firstBaseHi_, 0, sizeof(firstBaseHi_));
      std::memset(firstBaseLen1Hi_, 0, sizeof(firstBaseLen1Hi_));
      uint16_t prevB0 = 0u;
      bool mono = true;
      bool len1Contig = true;
      for (uint32_t i = 0u; i < hdr_->num_entries; ++i) {
        const uint16_t b0 = static_cast<uint16_t>(entries_[i].syls[0] >> 3);
        if (b0 >= kMaxIndexedBases || b0 < prevB0) {
          mono = false;
          break;
        }
        if (firstBaseHi_[b0] == 0u) {
          firstBaseLo_[b0] = i;
          firstBaseLen1Hi_[b0] = i;
        }
        if (entries_[i].len == 1u) {
          if (firstBaseLen1Hi_[b0] == i) {
            firstBaseLen1Hi_[b0] = i + 1u;
          } else {
            len1Contig = false;
          }
        }
        firstBaseHi_[b0] = i + 1u;
        prevB0 = b0;
      }
      firstBaseReady_ = mono;
      firstBaseLen1Ready_ = mono && len1Contig;
    }
    return true;
  }

  const char* entryText(const PhraseEntryRec& e) const {
    uint32_t off = e.packed_off & 0xFFFFFFu;
    uint32_t blen = (e.packed_off >> 24) & 0xFFu;
    if (off >= strPoolSize_ || static_cast<size_t>(blen) > (strPoolSize_ - off)) return "";
    if (std::memchr(strPool_ + off, '\0', strPoolSize_ - off) == nullptr) return "";
    return strPool_ + off;
  }

  uint32_t entryTextLen(const PhraseEntryRec& e) const {
    uint32_t off = e.packed_off & 0xFFFFFFu;
    uint32_t blen = (e.packed_off >> 24) & 0xFFu;
    if (off >= strPoolSize_ || static_cast<size_t>(blen) > (strPoolSize_ - off)) return 0u;
    if (std::memchr(strPool_ + off, '\0', strPoolSize_ - off) == nullptr) return 0u;
    return blen;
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

  static inline int compareTonelessFrom1(const PhraseEntryRec& e, const uint16_t* bases, int len) {
    const int cmpLen = std::min(static_cast<int>(e.len), len);
    for (int i = 1; i < cmpLen; ++i) {
      const uint16_t eb = static_cast<uint16_t>(e.syls[i] >> 3);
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
    uint32_t lo = 0u, hi = n;
    const bool useBaseGroup = firstBaseReady_;
    if (useBaseGroup) {
      if (b0 >= kMaxIndexedBases) return false;
      lo = firstBaseLo_[b0];
      hi = firstBaseHi_[b0];
      if (lo >= hi) return false;
      if (firstBaseLen1Ready_) {
        const uint32_t l1hi = firstBaseLen1Hi_[b0];
        if (len == 1) {
          if (l1hi <= lo) return false;
          outLo = lo;
          outHi = l1hi;
          return true;
        }
        lo = l1hi;
        if (lo >= hi) return false;
      }
    }
    const uint32_t groupHi = hi;
    const bool useLen2PlusFast = useBaseGroup && firstBaseLen1Ready_ && (len >= 2);
    const uint16_t b1 = (len >= 2) ? bases[1] : 0u;
    while (lo < hi) {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      const PhraseEntryRec& e = entries[mid];
      int cmp;
      if (useLen2PlusFast) {
        const uint16_t e1 = static_cast<uint16_t>(e.syls[1] >> 3);
        if (e1 != b1) cmp = (e1 < b1) ? -1 : 1;
        else if (len == 2) cmp = (e.len > 2u) ? 1 : 0;
        else cmp = compareTonelessFrom1(e, bases, len);
      } else if (useBaseGroup) {
        cmp = compareTonelessFrom1(e, bases, len);
      } else {
        const uint16_t e0 = static_cast<uint16_t>(e.syls[0] >> 3);
        if (e0 != b0) cmp = (e0 < b0) ? -1 : 1;
        else cmp = compareToneless(e, bases, len);
      }
      if (cmp < 0) lo = mid + 1u;
      else hi = mid;
    }
    if (lo >= groupHi || (useBaseGroup ? compareTonelessFrom1(entries[lo], bases, len)
                                       : compareToneless(entries[lo], bases, len)) != 0) {
      return false;
    }
    outLo = lo;
    // Galloping upper-bound from outLo: homophone groups are small (max ~50 entries),
    // avoiding ~16 cold PSRAM/cache binary-search jumps across 52,000 entries.
    uint32_t rlo = lo + 1u;
    uint32_t rhi = groupHi;
    uint32_t step = 1u;
    while (rlo < groupHi && (useBaseGroup ? compareTonelessFrom1(entries[rlo], bases, len)
                                          : compareToneless(entries[rlo], bases, len)) == 0) {
      rlo = (step < groupHi - rlo) ? (rlo + step) : groupHi;
      step = (step < (1u << 16)) ? (step << 1u) : step;
    }
    if (rlo < groupHi) rhi = rlo;
    uint32_t blo = lo + 1u;
    while (blo < rhi) {
      const uint32_t mid = blo + ((rhi - blo) >> 1);
      if ((useBaseGroup ? compareTonelessFrom1(entries[mid], bases, len)
                        : compareToneless(entries[mid], bases, len)) <= 0) {
        blo = mid + 1u;
      } else {
        rhi = mid;
      }
    }
    outHi = blo;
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
  int32_t maxBigramBonus_ = 0;
  bool firstBaseReady_ = false;
  uint32_t firstBaseLo_[512]{};
  uint32_t firstBaseHi_[512]{};
  bool firstBaseLen1Ready_ = false;
  uint32_t firstBaseLen1Hi_[512]{};
  static constexpr uint16_t kMaxIndexedBases = 512u;
  // Tuned on taurus_ime_v2.bin: 2-char sc>=120 0, 3-char sc>=100 83->30, 4-char sc>=100 4->0
  // while staying well below the -2500 wrong-tone hard penalty.
  static constexpr int32_t kSpanCohesionBonus = 2200;
  static constexpr int32_t kLongPhraseExtraBonus = 1000;
  uint16_t baseOrder_[kMaxIndexedBases]{};
  char baseFirstChar_[kMaxIndexedBases]{};
  uint16_t baseOrderCount_ = 0;
};


inline TaurusViterbiIme& sharedIme() {
  static TaurusViterbiIme inst;
  return inst;
}

}  // namespace taurus_viterbi
