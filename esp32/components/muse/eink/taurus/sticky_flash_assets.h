#pragma once

// Split-Partition Safe Flash Storage Manager (v3.0.24)
//   Raw "storage" (8 MB @ 0x1800000) : READ-ONLY shared assets for CrossPlay r148 (ota_1) & Muse (ota_0)
//     +0x020000 (0x1820000) sticky_zhuyin_dict.bin
//     +0x060000 (0x1860000) sticky_cjk_tc_mirror.bin (1AFT CJK OTF font — NEVER overwritten!)
//     +0x500000 (0x1D00000) taurus_ime_v2.bin
//   LittleFS "apps" (2 MB @ 0x1000000) : Writable /storage VFS for Muse (ota_0) (WAMR apps disabled on Sticky)
//     /storage/sleep_art/   : Custom Sleep Art
//     /storage/fonts/       : Shared UI Fonts (montserrat.ttf, symbols.ttf, unscii.ttf)
//     /storage/images/      : Offline Images & E-Book Cache
//     /storage/vault/       : Shared Notes & NVS Rescue Vault

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(ESP_PLATFORM) || defined(ESP32)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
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

static constexpr const char* kRawPartLabel = "storage";
static constexpr const char* kLfsPartLabel = "apps";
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
  if (!dst || len == 0u || partOffset > kStorageTotalBytes || len > (kStorageTotalBytes - partOffset)) return false;
#if STICKY_HAS_ESP_PARTITION
  const esp_partition_t* part = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, kRawPartLabel);
  if (!part || partOffset > part->size || len > (part->size - partOffset)) return false;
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
  if (magic != 0x59485A53u || ver != 1u || payloadBytes == 0u || payloadBytes > (kZhuyinDictSize - 24u)) return false;
  size_t total = 24u + static_cast<size_t>(payloadBytes);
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
  const uint64_t basesEnd = static_cast<uint64_t>(h.bases_off) + static_cast<uint64_t>(h.num_bases) * 12u;
  const uint64_t entriesEnd = static_cast<uint64_t>(h.entries_off) + static_cast<uint64_t>(h.num_entries) * 16u;
  const uint64_t bigramsEnd = static_cast<uint64_t>(h.bigrams_off) + static_cast<uint64_t>(h.num_bigrams) * 8u;
  if (h.bases_off < sizeof(h) || basesEnd > h.entries_off ||
      h.entries_off < sizeof(h) || entriesEnd > h.bigrams_off ||
      h.bigrams_off < sizeof(h) || bigramsEnd > h.str_off ||
      h.str_off >= kImePhraseDictSize) {
    return false;
  }
  struct RawEntry { uint8_t len; uint8_t pad; uint16_t syls[5]; uint32_t packed_off; };
  RawEntry chunk[64];
  uint64_t maxStrEnd = 0;
  uint32_t idx = 0;
  while (idx < h.num_entries) {
    uint32_t n = (h.num_entries - idx < 64u) ? (h.num_entries - idx) : 64u;
    size_t off = kImePhraseDictOffset + static_cast<size_t>(h.entries_off) + static_cast<size_t>(idx) * 16u;
    if (!readPartitionRaw(off, chunk, n * 16u)) return false;
    for (uint32_t i = 0; i < n; ++i) {
      uint64_t sOff = static_cast<uint64_t>(chunk[i].packed_off & 0xFFFFFFu);
      uint64_t bLen = static_cast<uint64_t>((chunk[i].packed_off >> 24) & 0xFFu);
      uint64_t end = sOff + bLen + 1u;
      if (end > maxStrEnd) maxStrEnd = end;
    }
    idx += n;
  }
  uint64_t total64 = static_cast<uint64_t>(h.str_off) + maxStrEnd;
  if (total64 <= sizeof(h) || total64 > kImePhraseDictSize) return false;
  size_t total = static_cast<size_t>(total64);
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

inline bool isPartitionBlankErased() {
#if STICKY_HAS_ESP_PARTITION
  const esp_partition_t* part = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, kLfsPartLabel);
  if (!part || part->size < kSectorSize) return false;
  uint8_t buf[512];
  const size_t probeLen = (part->size >= 2u * kSectorSize) ? (2u * kSectorSize) : kSectorSize;
  for (size_t off = 0; off < probeLen; off += sizeof(buf)) {
    if (esp_partition_read(part, off, buf, sizeof(buf)) != ESP_OK) return false;
    for (size_t i = 0; i < sizeof(buf); ++i) {
      if (buf[i] != 0xFFu) return false;
    }
  }
  return true;
#else
  return false;
#endif
}

inline bool ensureMounted() {
#if STICKY_HAS_ESP_PARTITION && STICKY_HAS_LITTLEFS
  static SemaphoreHandle_t s_mount_mtx = nullptr;
  static portMUX_TYPE s_mount_init_mux = portMUX_INITIALIZER_UNLOCKED;
  if (!s_mount_mtx) {
    SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
    if (created) {
      portENTER_CRITICAL(&s_mount_init_mux);
      if (!s_mount_mtx) {
        s_mount_mtx = created;
        created = nullptr;
      }
      portEXIT_CRITICAL(&s_mount_init_mux);
      if (created) vSemaphoreDelete(created);
    }
  }
  struct MountLock {
    SemaphoreHandle_t m;
    bool held;
    explicit MountLock(SemaphoreHandle_t mtx) : m(mtx), held(false) {
      if (m) held = (xSemaphoreTakeRecursive(m, pdMS_TO_TICKS(5000)) == pdTRUE);
    }
    ~MountLock() {
      if (held && m) xSemaphoreGiveRecursive(m);
    }
  } _mlock(s_mount_mtx);
  if (s_mount_mtx && !_mlock.held) return false;

  if (!esp_littlefs_mounted(kLfsPartLabel)) {
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path = kMountPoint;
    conf.partition_label = kLfsPartLabel;
    conf.format_if_mount_failed = false;
    conf.dont_mount = false;
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      /* Never blindly format on arbitrary mount failure; only format blank erased 0xFF "apps" partition.
       * Raw "storage" (0x1800000) is NEVER formatted or modified so CrossPlay r148's 1AFT font stays intact. */
      const bool isBlank = (err == ESP_FAIL) && isPartitionBlankErased();
      if (!isBlank) {
        ESP_LOGE("sticky_storage",
                 "Refusing auto-format of %s on mount failure (%s); preserving partition data",
                 kLfsPartLabel, esp_err_to_name(err));
        return false;
      }
      ESP_LOGW("sticky_storage", "Blank 0xFF '%s' partition detected; formatting LittleFS for /storage", kLfsPartLabel);
      conf.format_if_mount_failed = true;
      err = esp_vfs_littlefs_register(&conf);
      if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW("sticky_storage", "LittleFS mount failed on '%s' (%s)", kLfsPartLabel, esp_err_to_name(err));
        return false;
      }
      return true;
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

static constexpr size_t kMinFreeReserveBytes = 128u * 1024u; /* P1-3: keep 128 KB headroom on /storage */

enum class WriteStatus : uint8_t {
  Ok = 0,
  BadArgs = 1,
  NotMounted = 2,
  NoSpace = 3,
  IoError = 4,
};

inline WriteStatus writeFileAtomicEx(const char* path, const void* data, size_t len) {
  if (!path || !data || len == 0u) return WriteStatus::BadArgs;
  if (std::strlen(path) > 150u) return WriteStatus::BadArgs; /* P1-4: reject paths that would truncate .tmp/.bak */
#if STICKY_HAS_ESP_PARTITION
  if (!ensureMounted()) return WriteStatus::NotMounted;
#if STICKY_HAS_LITTLEFS
  if (std::strncmp(path, "/storage/", 9) == 0) {
    size_t total = 0, used = 0;
    if (esp_littlefs_info(kLfsPartLabel, &total, &used) == ESP_OK && total >= used) {
      const size_t free_bytes = total - used;
      if (len > SIZE_MAX - kMinFreeReserveBytes || free_bytes < (len + kMinFreeReserveBytes)) {
        return WriteStatus::NoSpace;
      }
    }
  }
#endif
  ensureDirs();
  char tmp[160];
  std::snprintf(tmp, sizeof(tmp), "%.150s.tmp", path);
  FILE* f = std::fopen(tmp, "wb");
  if (!f) return WriteStatus::IoError;
  const size_t n = std::fwrite(data, 1, len, f);
  bool io_ok = (n == len);
  if (io_ok && std::fflush(f) != 0) io_ok = false;
  const int fd = fileno(f);
  if (io_ok && fd >= 0 && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) io_ok = false;
  if (std::fclose(f) != 0) io_ok = false;
  if (!io_ok) {
    std::remove(tmp);
    return WriteStatus::IoError;
  }
  char bak[168];
  std::snprintf(bak, sizeof(bak), "%.150s.bak", path);
  std::remove(bak);
  const bool had_old = (std::rename(path, bak) == 0);
  if (std::rename(tmp, path) != 0) {
    if (had_old) std::rename(bak, path);
    std::remove(tmp);
    return WriteStatus::IoError;
  }
  if (had_old) std::remove(bak);
  return WriteStatus::Ok;
#else
  return WriteStatus::NotMounted;
#endif
}

inline bool writeFileAtomic(const char* path, const void* data, size_t len) {
  return writeFileAtomicEx(path, data, len) == WriteStatus::Ok;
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
  if (len == 0u || relOffset > kImePhraseDictSize || len > (kImePhraseDictSize - relOffset)) return false;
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

inline bool isSafeOfflineName(const char* name) {
  if (!name || !name[0] || name[0] == '.') return false;
  size_t len = 0;
  for (const char* p = name; *p; ++p, ++len) {
    unsigned char c = static_cast<unsigned char>(*p);
    if (c < 0x20u || c == '/' || c == '\\') return false;
    if (p[0] == '.' && p[1] == '.') return false;
    if (len >= 120u) return false;
  }
  return true;
}

inline bool loadOfflineImage(const char* name, uint8_t** outBuf, size_t* outLen) {
  if (!isSafeOfflineName(name)) return false;
  char path[160];
  std::snprintf(path, sizeof(path), "%s/%.120s", kOfflineImgDir, name);
  return loadFileToPsram(path, outBuf, outLen, 2u * 1024u * 1024u);
}

inline bool saveOfflineImage(const char* name, const void* data, size_t len) {
  if (!isSafeOfflineName(name) || len == 0u) return false;
  char path[160];
  std::snprintf(path, sizeof(path), "%s/%.120s", kOfflineImgDir, name);
  return writeFileAtomic(path, data, len);
}

}  // namespace sticky_flash_assets
