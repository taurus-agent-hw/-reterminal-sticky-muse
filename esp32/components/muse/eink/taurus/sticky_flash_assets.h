#pragma once

// Unified 8 MB Internal QSPI Flash ("storage" partition @ 0x1800000) LittleFS Manager
// Shared identically between Muse (ota_0) and CrossPlay (ota_1).
//   /storage/sleep_art/   : Custom Sleep Art
//   /storage/zhuyin/      : Shared Daqian Zhuyin Dictionary (sticky_zhuyin_dict.bin)
//   /storage/fonts/       : Shared Fonts (montserrat.ttf, symbols.ttf, unscii.ttf, CJK)
//   /storage/ime/         : Shared McBopomofo IME v2 Phrase/Bigram Dict (taurus_ime_v2.bin)
//   /storage/images/      : Offline Images & E-Book Cache
//   /storage/vault/       : Shared Notes & NVS Rescue Vault

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(ESP_PLATFORM) || defined(ESP32)
#include <esp_heap_caps.h>
#if __has_include("esp_littlefs.h")
#include <esp_littlefs.h>
#define STICKY_HAS_LITTLEFS 1
#else
#define STICKY_HAS_LITTLEFS 0
#endif
#include <esp_log.h>
#include <esp_partition.h>
#include <sys/stat.h>
#include <unistd.h>
#define STICKY_HAS_ESP_PARTITION 1
#else
#define STICKY_HAS_ESP_PARTITION 0
#endif

namespace sticky_flash_assets {

static constexpr size_t kStorageTotalBytes = 0x800000u;      // 8.00 MB
static constexpr size_t kSleepArtOffset = 0x000000u;
static constexpr size_t kSleepArtSize = 0x020000u;           // 128 KB
static constexpr size_t kZhuyinDictOffset = 0x020000u;
static constexpr size_t kZhuyinDictSize = 0x040000u;         // 256 KB
static constexpr size_t kFontMirrorOffset = 0x060000u;
static constexpr size_t kFontMirrorSize = 0x4A0000u;         // 4.625 MB
static constexpr size_t kImePhraseDictOffset = 0x500000u;
static constexpr size_t kImePhraseDictSize = 0x180000u;      // 1.50 MB
static constexpr size_t kBookCacheOffset = 0x680000u;
static constexpr size_t kBookCacheSize = 0x080000u;          // 512 KB
static constexpr size_t kNoteNvsVaultOffset = 0x700000u;
static constexpr size_t kNoteNvsVaultSize = 0x100000u;       // 1.00 MB
static constexpr size_t kSectorSize = 4096u;

static constexpr const char* kMountPoint = "/storage";
static constexpr const char* kZhuyinDictPath = "/storage/zhuyin/sticky_zhuyin_dict.bin";
static constexpr const char* kImePhraseDictPath = "/storage/ime/taurus_ime_v2.bin";
static constexpr const char* kSleepArtPath = "/storage/sleep_art/sleep_art.bin";
static constexpr const char* kFontDir = "/storage/fonts";
static constexpr const char* kOfflineImgDir = "/storage/images";

inline void freePsramBuf(void* p) {
  if (!p) return;
#if STICKY_HAS_ESP_PARTITION
  heap_caps_free(p);
#else
  std::free(p);
#endif
}

inline bool readPartitionRaw(size_t partOffset, void* dst, size_t len) {
  if (!dst || len == 0u || (partOffset + len) > kStorageTotalBytes) return false;
#if STICKY_HAS_ESP_PARTITION
  const esp_partition_t* part = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
  if (!part || (partOffset + len) > part->size) return false;
  return esp_partition_read(part, partOffset, dst, len) == ESP_OK;
#else
  (void)partOffset;
  return false;
#endif
}

inline uint8_t* allocPsramBuf(size_t bytes) {
#if STICKY_HAS_ESP_PARTITION
  void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
  return static_cast<uint8_t*>(p);
#else
  return static_cast<uint8_t*>(std::malloc(bytes));
#endif
}

inline bool rescueRawZhuyinToPsram(uint8_t** outBuf, size_t* outLen) {
  if (!outBuf || !outLen) return false;
  *outBuf = nullptr;
  *outLen = 0;
  uint8_t hdr[24]{};
  if (!readPartitionRaw(kZhuyinDictOffset, hdr, sizeof(hdr))) return false;
  uint32_t magic = 0, payloadBytes = 0;
  uint16_t ver = 0;
  std::memcpy(&magic, hdr + 0, 4);
  std::memcpy(&ver, hdr + 4, 2);
  std::memcpy(&payloadBytes, hdr + 16, 4);
  size_t total = 24u + static_cast<size_t>(payloadBytes);
  if (magic != 0x59485A53u || ver != 1u || total <= 24u || total > kZhuyinDictSize) return false;
  uint8_t* buf = allocPsramBuf(total);
  if (!buf) return false;
  if (!readPartitionRaw(kZhuyinDictOffset, buf, total)) {
    freePsramBuf(buf);
    return false;
  }
  *outBuf = buf;
  *outLen = total;
  return true;
}

inline bool rescueRawImeToPsram(uint8_t** outBuf, size_t* outLen) {
  if (!outBuf || !outLen) return false;
  *outBuf = nullptr;
  *outLen = 0;
  struct RawTme2Hdr {
    char magic[4];
    uint16_t version;
    uint16_t num_bases;
    uint32_t num_entries;
    uint32_t num_bigrams;
    uint32_t bases_off;
    uint32_t entries_off;
    uint32_t bigrams_off;
    uint32_t str_off;
  } h{};
  if (!readPartitionRaw(kImePhraseDictOffset, &h, sizeof(h))) return false;
  if (std::memcmp(h.magic, "TME2", 4) != 0 || h.version != 2u) return false;
  if (h.str_off < h.bigrams_off || h.str_off >= kImePhraseDictSize) return false;
  uint64_t entriesEnd = static_cast<uint64_t>(h.entries_off) + static_cast<uint64_t>(h.num_entries) * 16u;
  if (h.entries_off > h.bigrams_off || entriesEnd > h.bigrams_off) return false;
  struct RawEntry { uint8_t len; uint8_t pad; uint16_t syls[5]; uint32_t packed_off; };
  RawEntry chunk[64];
  size_t maxStrEnd = 0;
  uint32_t idx = 0;
  while (idx < h.num_entries) {
    uint32_t n = (h.num_entries - idx < 64u) ? (h.num_entries - idx) : 64u;
    size_t off = kImePhraseDictOffset + static_cast<size_t>(h.entries_off) + static_cast<size_t>(idx) * 16u;
    if (!readPartitionRaw(off, chunk, n * 16u)) return false;
    for (uint32_t i = 0; i < n; ++i) {
      size_t sOff = static_cast<size_t>(chunk[i].packed_off & 0xFFFFFFu);
      size_t bLen = static_cast<size_t>((chunk[i].packed_off >> 24) & 0xFFu);
      size_t end = sOff + bLen + 1u;
      if (end > maxStrEnd) maxStrEnd = end;
    }
    idx += n;
  }
  size_t total = static_cast<size_t>(h.str_off) + maxStrEnd;
  if (total <= sizeof(h) || total > kImePhraseDictSize) return false;
  uint8_t* buf = allocPsramBuf(total);
  if (!buf) return false;
  if (!readPartitionRaw(kImePhraseDictOffset, buf, total)) {
    freePsramBuf(buf);
    return false;
  }
  *outBuf = buf;
  *outLen = total;
  return true;
}

inline void ensureDirs();
inline bool writeFileAtomic(const char* path, const void* data, size_t len);

inline bool ensureMounted() {
#if STICKY_HAS_ESP_PARTITION && STICKY_HAS_LITTLEFS
  static bool s_migrated = false;
  if (!esp_littlefs_mounted("storage")) {
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path = kMountPoint;
    conf.partition_label = "storage";
    conf.format_if_mount_failed = false;
    conf.dont_mount = false;
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      /* Raw partition not yet LittleFS-formatted: rescue raw assets to PSRAM before formatting */
      uint8_t* rawZhy = nullptr; size_t rawZhyLen = 0;
      uint8_t* rawIme = nullptr; size_t rawImeLen = 0;
      rescueRawZhuyinToPsram(&rawZhy, &rawZhyLen);
      rescueRawImeToPsram(&rawIme, &rawImeLen);

      conf.format_if_mount_failed = true;
      err = esp_vfs_littlefs_register(&conf);
      if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        freePsramBuf(rawZhy);
        freePsramBuf(rawIme);
        ESP_LOGW("sticky_storage", "LittleFS mount failed (%s)", esp_err_to_name(err));
        return false;
      }
      s_migrated = true;
      if (rawZhy && rawZhyLen > 0u) {
        if (writeFileAtomic(kZhuyinDictPath, rawZhy, rawZhyLen)) {
          ESP_LOGW("sticky_storage", "Auto-migrated raw Zhuyin dict (%u B) to LittleFS", (unsigned)rawZhyLen);
        }
        freePsramBuf(rawZhy);
      }
      if (rawIme && rawImeLen > 0u) {
        if (writeFileAtomic(kImePhraseDictPath, rawIme, rawImeLen)) {
          ESP_LOGW("sticky_storage", "Auto-migrated raw IME v2 dict (%u B) to LittleFS", (unsigned)rawImeLen);
        }
        freePsramBuf(rawIme);
      }
      return true;
    }
  }
  if (!s_migrated) {
    s_migrated = true;
    struct stat st{};
    if (stat(kZhuyinDictPath, &st) != 0 || st.st_size <= 0) {
      uint8_t* rawZhy = nullptr; size_t rawZhyLen = 0;
      if (rescueRawZhuyinToPsram(&rawZhy, &rawZhyLen)) {
        if (writeFileAtomic(kZhuyinDictPath, rawZhy, rawZhyLen)) {
          ESP_LOGW("sticky_storage", "Migrated raw Zhuyin dict (%u B) to LittleFS", (unsigned)rawZhyLen);
        }
        freePsramBuf(rawZhy);
      }
    }
    if (stat(kImePhraseDictPath, &st) != 0 || st.st_size <= 0) {
      uint8_t* rawIme = nullptr; size_t rawImeLen = 0;
      if (rescueRawImeToPsram(&rawIme, &rawImeLen)) {
        if (writeFileAtomic(kImePhraseDictPath, rawIme, rawImeLen)) {
          ESP_LOGW("sticky_storage", "Migrated raw IME v2 dict (%u B) to LittleFS", (unsigned)rawImeLen);
        }
        freePsramBuf(rawIme);
      }
    }
  }
  return true;
#else
  return false;
#endif
}

inline void ensureDirs() {
#if STICKY_HAS_ESP_PARTITION
  if (!ensureMounted()) return;
  const char* dirs[] = {
      "/storage/zhuyin",
      "/storage/ime",
      "/storage/fonts",
      "/storage/sleep_art",
      "/storage/images",
      "/storage/vault",
  };
  for (const char* d : dirs) {
    if (mkdir(d, 0755) != 0 && errno != EEXIST) {
      ESP_LOGW("sticky_storage", "mkdir %s failed (%d)", d, errno);
    }
  }
#endif
}

inline bool fileExists(const char* path, size_t* outSize = nullptr) {
#if STICKY_HAS_ESP_PARTITION
  if (!path || !ensureMounted()) return false;
  struct stat st {};
  if (stat(path, &st) != 0 || st.st_size <= 0) return false;
  if (outSize) *outSize = static_cast<size_t>(st.st_size);
  return true;
#else
  (void)path;
  (void)outSize;
  return false;
#endif
}

inline bool loadFileToPsram(const char* path, uint8_t** outBuf, size_t* outLen,
                            size_t maxBytes = 4u * 1024u * 1024u) {
  if (!path || !outBuf || !outLen) return false;
  *outBuf = nullptr;
  *outLen = 0;
#if STICKY_HAS_ESP_PARTITION
  size_t sz = 0;
  if (!fileExists(path, &sz) || sz == 0 || sz > maxBytes) return false;
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  uint8_t* buf = static_cast<uint8_t*>(
      heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buf) buf = static_cast<uint8_t*>(std::malloc(sz));
  if (!buf) {
    std::fclose(f);
    return false;
  }
  const size_t n = std::fread(buf, 1, sz, f);
  std::fclose(f);
  if (n != sz) {
    heap_caps_free(buf);
    return false;
  }
  *outBuf = buf;
  *outLen = sz;
  return true;
#else
  (void)maxBytes;
  return false;
#endif
}

inline bool writeFileAtomic(const char* path, const void* data, size_t len) {
  if (!path || !data || len == 0u) return false;
#if STICKY_HAS_ESP_PARTITION
  ensureDirs();
  char tmp[160];
  std::snprintf(tmp, sizeof(tmp), "%.150s.tmp", path);
  FILE* f = std::fopen(tmp, "wb");
  if (!f) return false;
  const size_t n = std::fwrite(data, 1, len, f);
  std::fflush(f);
  int fd = fileno(f);
  if (fd >= 0) fsync(fd);
  std::fclose(f);
  if (n != len) {
    std::remove(tmp);
    return false;
  }
  std::remove(path);
  if (std::rename(tmp, path) != 0) {
    std::remove(tmp);
    return false;
  }
  return true;
#else
  return false;
#endif
}

inline bool readFileSlice(const char* path, size_t offset, void* dst, size_t len) {
  if (!path || !dst || len == 0u) return false;
#if STICKY_HAS_ESP_PARTITION
  if (!ensureMounted()) return false;
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  if (offset > 0 && std::fseek(f, static_cast<long>(offset), SEEK_SET) != 0) {
    std::fclose(f);
    return false;
  }
  const size_t n = std::fread(dst, 1, len, f);
  std::fclose(f);
  return n == len;
#else
  (void)offset;
  return false;
#endif
}

inline bool readZhuyinDict(void* dst, size_t len) {
  if (len == 0u || len > kZhuyinDictSize) return false;
  if (readFileSlice(kZhuyinDictPath, 0, dst, len)) return true;
  return readPartitionRaw(kZhuyinDictOffset, dst, len);
}

inline bool writeZhuyinDict(const void* src, size_t len) {
  if (len == 0u || len > kZhuyinDictSize) return false;
  return writeFileAtomic(kZhuyinDictPath, src, len);
}

inline bool readImePhraseDict(size_t relOffset, void* dst, size_t len) {
  if (len == 0u || (relOffset + len) > kImePhraseDictSize) return false;
  if (readFileSlice(kImePhraseDictPath, relOffset, dst, len)) return true;
  return readPartitionRaw(kImePhraseDictOffset + relOffset, dst, len);
}

inline bool writeImePhraseDict(const void* src, size_t len) {
  if (len == 0u || len > kImePhraseDictSize) return false;
  return writeFileAtomic(kImePhraseDictPath, src, len);
}

inline bool readSleepArt(void* dst, size_t len) {
  if (len == 0u || len > kSleepArtSize) return false;
  return readFileSlice(kSleepArtPath, 0, dst, len);
}

inline bool writeSleepArt(const void* src, size_t len) {
  if (len == 0u || len > kSleepArtSize) return false;
  return writeFileAtomic(kSleepArtPath, src, len);
}

inline bool loadOfflineImage(const char* name, uint8_t** outBuf, size_t* outLen) {
  if (!name || !name[0]) return false;
  char path[160];
  std::snprintf(path, sizeof(path), "%s/%.120s", kOfflineImgDir, name);
  return loadFileToPsram(path, outBuf, outLen, 2u * 1024u * 1024u);
}

inline bool saveOfflineImage(const char* name, const void* data, size_t len) {
  if (!name || !name[0] || len == 0u) return false;
  char path[160];
  std::snprintf(path, sizeof(path), "%s/%.120s", kOfflineImgDir, name);
  return writeFileAtomic(path, data, len);
}

}  // namespace sticky_flash_assets
