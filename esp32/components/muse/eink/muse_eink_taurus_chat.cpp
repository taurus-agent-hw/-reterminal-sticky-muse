/*
 * Taurus Sticky v2.1 Gboard-style Traditional Chinese (Daqian Zhuyin) +
 * Associative Phrase Predictions + One-Tap Quick Prompts +
 * 22px Noto Sans CJK TC Reading Font + Local 20-Turn PSRAM/LittleFS History +
 * Manual Long-Reply Pagination + Hybrid Handwriting (2.5s Cloud Timeout + $1 Offline) +
 * E-Ink Ghosting Protection + 75s Idle Auto-Standby for Seeed reTerminal Sticky.
 */

#include "muse_eink_taurus_chat.h"
#include "muse_clock.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <sys/stat.h>
#include <time.h>
#include <cstdlib>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_chat.h"
extern "C" {
#include "muse_input.h"
#ifdef ESP_PLATFORM
#include "esp_partition.h"
#endif
}
extern "C" {
#include "muse_state.h"
}
#include "muse_sticky_push.h"
#include "cJSON.h"
#ifdef ESP_PLATFORM
#include "esp_crc.h"
#endif

#include "taurus/sticky_bopomofo_glyphs.h"
#include "taurus/sticky_keyboard.h"
#include "taurus/taurus_phrase_dict.h"

#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
extern const uint8_t sticky_zhuyin_dict_bin_start[] asm("_binary_sticky_zhuyin_dict_bin_start");
extern const uint8_t sticky_zhuyin_dict_bin_end[] asm("_binary_sticky_zhuyin_dict_bin_end");
#endif

namespace muse_eink {

static const char *TAG = "muse.taurus_chat";

/* Tuning constants */
static constexpr int kMaxHistoryTurns = 16;
static constexpr int64_t kIdleCloseUs = 120LL * 1000000LL;     /* 120s idle -> standby face */
static constexpr int64_t kIdleReadCloseUs = 180LL * 1000000LL; /* 180s idle in collapsed reading mode */
static constexpr int kCloudHwTimeoutMs = 2500;
static constexpr uint32_t kHistoryMagicV2 = 0x54434832u;   /* "TCH2" (1024B reply, 20 turns) */
static constexpr uint32_t kHistoryMagicV3 = 0x54434833u;   /* "TCH3" (2048B reply, 20 turns) */
static constexpr uint32_t kHistoryMagicV4 = 0x54434834u;   /* "TCH4" (6144B reply, 16 turns) */
static constexpr uint32_t kHistoryMagic = 0x54434835u;     /* "TCH5" (v5 timeline + CRC32) */

static constexpr uint8_t kSrcChat = 0;
static constexpr uint8_t kSrcPushText = 1;
static constexpr uint8_t kSrcPushImage = 2;

static constexpr uint8_t kFlagUnread = (1u << 0);
static constexpr uint8_t kFlagUrgent = (1u << 1);
static constexpr uint8_t kFlagTsFromPush = (1u << 2);

struct ChatTurnV2 {
    char user_text[256];
    char reply_text[1024];
};

struct ChatTurnV3 {
    char user_text[256];
    char reply_text[2048];
};

struct ChatTurnV4 {
    char user_text[256];
    char reply_text[6144];
};

struct ChatTurn {
    uint8_t source;
    uint8_t flags;
    uint8_t layout;         /* 0=message, 1=card, 2=big */
    uint8_t reserved;
    uint32_t seq_id;
    int64_t ts;
    char push_id[40];
    char title[96];
    char image_path[64];
    char user_text[192];
    char reply_text[6144];
};

struct HistoryHeaderV4 {
    uint32_t magic;
    uint16_t count;
    uint16_t head;
};

struct HistoryHeader {
    uint32_t magic;
    uint16_t count;
    uint16_t head;
    uint32_t crc32;
    uint32_t next_seq;
};

enum class HwNetStatus : uint8_t { Idle = 0, CloudBusy = 1, CloudOk = 2, OfflineFallback = 3 };

static bool s_open = false;
static bool s_inited = false;
static bool s_kbd_res_loaded = false;
static sticky_keyboard::ZhuyinDict &s_dict = sticky_keyboard::sharedZhuyinDict();
static taurus_phrase::SdPhraseStore s_sd_phrases;
static taurus_viterbi::TaurusViterbiIme &s_viterbi_ime = taurus_viterbi::sharedIme();
static taurus_phrase::ContextLearner s_ctx_learner;
static sticky_keyboard::AdaptiveKeyboard s_kbd;
static char s_last_heard[256] = "";
static sticky_perf::DirtyRect s_pressed_rect{};
static bool s_bs_down = false;
static int64_t s_bs_down_us = 0;
static int64_t s_bs_repeat_us = 0;
static sticky_handwriting::StrokePad s_hw;
static int8_t s_active_group = -1;
static char s_last_sent[192] = "";
static std::atomic<bool> s_hw_busy{false};
static SemaphoreHandle_t s_hw_mutex = nullptr;
static std::atomic<bool> s_hw_dirty{false};
static std::atomic<uint8_t> s_hw_status{0};
static bool s_voice_active = false;
static bool s_last_thinking = false;
static bool s_kbd_collapsed = false;

/* E-ink ghosting & idle power management */
static int s_partial_count = 0;
static int64_t s_last_activity_us = 0;

/* Local 20-turn PSRAM + LittleFS history cache */
static ChatTurn *s_hist = nullptr;
static SemaphoreHandle_t s_hist_mutex = nullptr;
static int s_hist_count = 0;
static int s_hist_head = 0;
static uint32_t s_hist_next_seq = 1;
static int64_t s_push_expire_us = 0;
static bool s_push_card_active = false;
static std::atomic<bool> s_push_open_requested{false};

static void hist_lock(void) {
    if (!s_hist_mutex) s_hist_mutex = xSemaphoreCreateRecursiveMutex();
    if (s_hist_mutex) xSemaphoreTakeRecursive(s_hist_mutex, portMAX_DELAY);
}
static void hist_unlock(void) {
    if (s_hist_mutex) xSemaphoreGiveRecursive(s_hist_mutex);
}
static uint32_t hist_crc32(const void *data, size_t len) {
#ifdef ESP_PLATFORM
    return esp_crc32_le(0, static_cast<const uint8_t *>(data), len);
#else
    (void)data; (void)len; return 0;
#endif
}
static bool s_hist_mode = false;
static int s_hist_view_idx = 0; /* 0 = newest, 1 = previous, ... */
static constexpr size_t kReplyBufSz = 6144;
static char *s_last_captured_reply = nullptr;
static portMUX_TYPE s_pending_mux = portMUX_INITIALIZER_UNLOCKED;
static char *s_pending_reply = nullptr;
static char s_pending_user_label[64] = "";
static bool s_pending_auto_open = false;
static bool s_pending_reply_dirty = false;
static std::atomic<int> s_unread_ext_count{0};

static char *ensure_last_reply_buf(void)
{
    if (!s_last_captured_reply) {
        s_last_captured_reply = (char *)heap_caps_calloc(1, kReplyBufSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_last_captured_reply) s_last_captured_reply = (char *)calloc(1, kReplyBufSz);
    }
    return s_last_captured_reply;
}

static char *ensure_pending_reply_buf(void)
{
    if (!s_pending_reply) {
        s_pending_reply = (char *)heap_caps_calloc(1, kReplyBufSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_pending_reply) s_pending_reply = (char *)calloc(1, kReplyBufSz);
    }
    return s_pending_reply;
}

static bool is_transient_caption(const char *s)
{
    if (!s || !s[0]) return true;
    if (strncmp(s, "SENT: ", 6) == 0) return true;
    if (strncmp(s, "Recording", 9) == 0) return true;
    if (strncmp(s, "Note sent", 9) == 0) return true;
    if (strncmp(s, "HEY MUSE", 8) == 0) return true;
    static const char *const kTransient[] = {
        "ASKING MUSE...", "CONNECTING TO MUSE...", "WAITING FOR MUSE...",
        "One moment...", "Muse has an answer", "Hanging up...",
        "Muse 思考中...", "Waking up...", "LISTENING...",
        "No reply yet", "INTERRUPTED", "Saved note sent",
        "Sending saved note", "Sending voice note",
    };
    for (const char *t : kTransient) {
        if (strcmp(s, t) == 0) return true;
    }
    return false;
}

/* Manual pagination state for long replies */
static int s_reply_page = 0;
static int s_reply_total_pages = 1;
static char s_paged_reply_sig[48] = "";

/* Dynamic Quick Bar items (Quick Prompts when input empty, Associative Phrases when typing) */
static constexpr size_t kMaxBarItems = 6;
static char s_bar_items[kMaxBarItems][24] = {};
static size_t s_bar_count = 0;
static bool s_bar_is_assoc = false;
static bool s_bar_has_voice_edit = false;
static char s_sd_prompts[kMaxBarItems][24] = {};
static size_t s_sd_prompt_count = 0;
static char s_nvs_qr_items[kMaxBarItems][24] = {};
static size_t s_nvs_qr_count = 0;

static void load_nvs_quick_reply(void)
{
    s_nvs_qr_count = 0;
    cJSON *arr = sticky_quick_reply_get_json();
    if (arr && cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n && s_nvs_qr_count < kMaxBarItems; ++i) {
            cJSON *it = cJSON_GetArrayItem(arr, i);
            if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                snprintf(s_nvs_qr_items[s_nvs_qr_count++], sizeof(s_nvs_qr_items[0]), "%.23s", it->valuestring);
            }
        }
    }
    if (arr) cJSON_Delete(arr);
}

static Color tone_to_color(uint8_t tone)
{
    return (tone == sticky_ui_theme::G0) ? Color::White : Color::Black;
}

static void note_partial_refresh(bool force_clean = false)
{
    if (force_clean) {
        s_partial_count = 0;
        request_clean_refresh();
    } else {
        ++s_partial_count;
        request_draw();
    }
}

/* --- Local 20-turn PSRAM + dedicated Flash ("files" partition @ 0xa30000) persistence --- */
static uint64_t s_sd_last_hash = 0;

static uint64_t fnv1a_pair(const char *a, const char *b)
{
    uint64_t h = 14695981039346656037ULL;
    if (a) {
        for (const unsigned char *p = reinterpret_cast<const unsigned char *>(a); *p; ++p) {
            h ^= *p;
            h *= 1099511628211ULL;
        }
    }
    h ^= 0xFFu;
    h *= 1099511628211ULL;
    if (b) {
        for (const unsigned char *p = reinterpret_cast<const unsigned char *>(b); *p; ++p) {
            h ^= *p;
            h *= 1099511628211ULL;
        }
    }
    return h;
}

static void sd_archive_turn(const ChatTurn &turn)
{
    if (!turn.reply_text[0]) return;
    uint64_t h = fnv1a_pair(turn.user_text, turn.reply_text);
    if (h == s_sd_last_hash) return;
    struct stat st{};
    if (stat("/sdcard", &st) != 0) return;
    mkdir("/sdcard/sticky", 0775);
    mkdir("/sdcard/sticky/chats", 0775);

    time_t now = 0;
    time(&now);
    struct tm tm_now{};
    localtime_r(&now, &tm_now);
    char path[96]{};
    char ts[40]{};
    if (tm_now.tm_year + 1900 >= 2024) {
        snprintf(path, sizeof(path), "/sdcard/sticky/chats/%04d-%02d.md",
                 tm_now.tm_year + 1900, tm_now.tm_mon + 1);
        snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
                 tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                 tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    } else {
        snprintf(path, sizeof(path), "/sdcard/sticky/chats/archive.md");
        snprintf(ts, sizeof(ts), "Sticky Chat");
    }
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "## %s\n**我：** %s\n\n**Muse：** %s\n\n",
            ts,
            turn.user_text[0] ? turn.user_text : "(對話)",
            turn.reply_text);
    fclose(f);
    s_sd_last_hash = h;
}

static void sd_archive_latest_if_ready(void)
{
    if (!s_hist || s_hist_count <= 0) return;
    int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
    sd_archive_turn(s_hist[latest]);
}

static void history_save_disk(void)
{
    if (!s_hist) return;
    const int safe_count = (s_hist_count < 0) ? 0 : (s_hist_count > kMaxHistoryTurns ? kMaxHistoryTurns : s_hist_count);
    const int safe_head = (s_hist_head < 0) ? 0 : (s_hist_head % kMaxHistoryTurns);
#ifdef ESP_PLATFORM
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "chat_hist");
    if (!part) return;
    const size_t body_sz = sizeof(ChatTurn) * kMaxHistoryTurns;
    const size_t data_sz = sizeof(HistoryHeader) + body_sz;
    const size_t erase_sz = ((data_sz + 4095u) / 4096u) * 4096u;
    if (erase_sz > part->size) return;
    if (esp_partition_erase_range(part, 0, erase_sz) != ESP_OK) return;
    HistoryHeader hdr{kHistoryMagic, (uint16_t)safe_count, (uint16_t)safe_head,
                      hist_crc32(s_hist, body_sz), s_hist_next_seq};
    if (esp_partition_write(part, 0, &hdr, sizeof(hdr)) != ESP_OK) return;
    if (esp_partition_write(part, sizeof(hdr), s_hist, body_sz) != ESP_OK) return;
#else
    (void)safe_count;
    (void)safe_head;
#endif
}

static void history_load_disk(void)
{
    if (!s_hist) return;
#ifdef ESP_PLATFORM
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "chat_hist");
    if (!part) return;
    HistoryHeader hdr{};
    if (esp_partition_read(part, 0, &hdr, sizeof(hdr)) == ESP_OK) {
        if (hdr.magic == kHistoryMagic && hdr.count <= kMaxHistoryTurns && hdr.head < kMaxHistoryTurns) {
            const size_t body_sz = sizeof(ChatTurn) * kMaxHistoryTurns;
            if (esp_partition_read(part, sizeof(hdr), s_hist, body_sz) == ESP_OK) {
                uint32_t crc = hist_crc32(s_hist, body_sz);
                if (crc == hdr.crc32 || hdr.crc32 == 0) {
                    s_hist_count = hdr.count;
                    s_hist_head = hdr.head;
                    s_hist_next_seq = hdr.next_seq > 0 ? hdr.next_seq : (uint32_t)(hdr.count + 1);
                    ESP_LOGI(TAG, "Restored %d turns (v5, crc OK) from 'chat_hist'", s_hist_count);
                } else {
                    ESP_LOGW(TAG, "chat_hist v5 CRC mismatch (got %08x want %08x); resetting", (unsigned)crc, (unsigned)hdr.crc32);
                    memset(s_hist, 0, body_sz);
                }
            }
        } else if (hdr.magic == kHistoryMagicV4 && hdr.count <= kMaxHistoryTurns && hdr.head < kMaxHistoryTurns) {
            ChatTurnV4 *v4 = static_cast<ChatTurnV4 *>(
                heap_caps_calloc(kMaxHistoryTurns, sizeof(ChatTurnV4), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (v4 && esp_partition_read(part, sizeof(HistoryHeaderV4), v4, sizeof(ChatTurnV4) * kMaxHistoryTurns) == ESP_OK) {
                const int keep = hdr.count;
                for (int i = 0; i < keep; ++i) {
                    int src = (hdr.head - keep + i + kMaxHistoryTurns * 2) % kMaxHistoryTurns;
                    memset(&s_hist[i], 0, sizeof(ChatTurn));
                    s_hist[i].source = kSrcChat;
                    s_hist[i].seq_id = s_hist_next_seq++;
                    strlcpy(s_hist[i].user_text, v4[src].user_text, sizeof(s_hist[i].user_text));
                    strlcpy(s_hist[i].reply_text, v4[src].reply_text, sizeof(s_hist[i].reply_text));
                }
                s_hist_count = keep;
                s_hist_head = keep % kMaxHistoryTurns;
                history_save_disk();
                ESP_LOGI(TAG, "Migrated %d chat turns (v4->v5) from flash", s_hist_count);
            }
            if (v4) heap_caps_free(v4);
        } else if ((hdr.magic == kHistoryMagicV3 || hdr.magic == kHistoryMagicV2) &&
                   hdr.count <= 20 && hdr.head < 20) {
            const int old_cap = 20;
            const int keep = hdr.count > kMaxHistoryTurns ? kMaxHistoryTurns : (int)hdr.count;
            if (hdr.magic == kHistoryMagicV3) {
                ChatTurnV3 *v3 = static_cast<ChatTurnV3 *>(
                    heap_caps_calloc(old_cap, sizeof(ChatTurnV3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (v3 && esp_partition_read(part, sizeof(HistoryHeaderV4), v3, sizeof(ChatTurnV3) * old_cap) == ESP_OK) {
                    for (int i = 0; i < keep; ++i) {
                        int src = (hdr.head - keep + i + old_cap * 2) % old_cap;
                        memset(&s_hist[i], 0, sizeof(ChatTurn));
                        s_hist[i].source = kSrcChat;
                        s_hist[i].seq_id = s_hist_next_seq++;
                        strlcpy(s_hist[i].user_text, v3[src].user_text, sizeof(s_hist[i].user_text));
                        strlcpy(s_hist[i].reply_text, v3[src].reply_text, sizeof(s_hist[i].reply_text));
                    }
                    s_hist_count = keep;
                    s_hist_head = keep % kMaxHistoryTurns;
                    history_save_disk();
                    ESP_LOGI(TAG, "Migrated %d chat turns (v3->v5) from flash", s_hist_count);
                }
                if (v3) heap_caps_free(v3);
            } else {
                ChatTurnV2 *v2 = static_cast<ChatTurnV2 *>(
                    heap_caps_calloc(old_cap, sizeof(ChatTurnV2), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (v2 && esp_partition_read(part, sizeof(HistoryHeaderV4), v2, sizeof(ChatTurnV2) * old_cap) == ESP_OK) {
                    for (int i = 0; i < keep; ++i) {
                        int src = (hdr.head - keep + i + old_cap * 2) % old_cap;
                        memset(&s_hist[i], 0, sizeof(ChatTurn));
                        s_hist[i].source = kSrcChat;
                        s_hist[i].seq_id = s_hist_next_seq++;
                        strlcpy(s_hist[i].user_text, v2[src].user_text, sizeof(s_hist[i].user_text));
                        strlcpy(s_hist[i].reply_text, v2[src].reply_text, sizeof(s_hist[i].reply_text));
                    }
                    s_hist_count = keep;
                    s_hist_head = keep % kMaxHistoryTurns;
                    history_save_disk();
                    ESP_LOGI(TAG, "Migrated %d chat turns (v2->v5) from flash", s_hist_count);
                }
                if (v2) heap_caps_free(v2);
            }
        }
    }
#endif
}

static void history_push_user(const char *user_msg)
{
    if (!s_hist || !user_msg || !user_msg[0]) return;
    sd_archive_latest_if_ready();
    int slot = s_hist_head;
    s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
    if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
    memset(&s_hist[slot], 0, sizeof(ChatTurn));
    s_hist[slot].source = kSrcChat;
    s_hist[slot].seq_id = s_hist_next_seq++;
    s_hist[slot].ts = (int64_t)time(NULL);
    snprintf(s_hist[slot].user_text, sizeof(s_hist[slot].user_text), "%.191s", user_msg);
    s_hist[slot].reply_text[0] = '\0';
    s_hist_view_idx = 0;
    s_reply_page = 0;
    history_save_disk();
}

static void history_update_latest_reply(const char *reply, const char *override_user_label = nullptr)
{
    if (!s_hist || is_transient_caption(reply)) return;
    char *lb = ensure_last_reply_buf();
    if (!lb || (!override_user_label && strcmp(lb, reply) == 0)) return;
    strlcpy(lb, reply, kReplyBufSz);
    s_last_activity_us = esp_timer_get_time();
    if (override_user_label && override_user_label[0]) {
        sd_archive_latest_if_ready();
        int slot = s_hist_head;
        s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
        if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
        strlcpy(s_hist[slot].user_text, override_user_label, sizeof(s_hist[slot].user_text));
        strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
        strlcpy(s_last_sent, override_user_label, sizeof(s_last_sent));
        s_hist_mode = false;
        s_hist_view_idx = 0;
        s_reply_page = 0;
    } else if (s_hist_count == 0) {
        /* Voice turn or first reply without typed prompt */
        int slot = s_hist_head;
        s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
        s_hist_count = 1;
        strlcpy(s_hist[slot].user_text, s_last_heard[0] ? s_last_heard : "(語音對話)", sizeof(s_hist[slot].user_text));
        strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
    } else {
        int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
        if (s_hist[latest].reply_text[0] &&
            strncmp(s_hist[latest].reply_text, reply, strlen(s_hist[latest].reply_text)) != 0 &&
            strncmp(reply, s_hist[latest].reply_text, strlen(reply)) != 0 &&
            strcmp(s_hist[latest].user_text, "(語音對話)") != 0 &&
            s_last_sent[0] == '\0') {
            /* New voice turn after an earlier turn */
            sd_archive_latest_if_ready();
            int slot = s_hist_head;
            s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
            if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
            strlcpy(s_hist[slot].user_text, s_last_heard[0] ? s_last_heard : "(語音對話)", sizeof(s_hist[slot].user_text));
            strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
        } else {
            strlcpy(s_hist[latest].reply_text, reply, sizeof(s_hist[latest].reply_text));
        }
    }
    s_ctx_learner.learnFromReply(reply);
    s_kbd.setReplyHintUcs2(taurus_viterbi::lastUtf8Ucs2(reply, strlen(reply)));
    history_save_disk();
}

static const ChatTurn *history_get_turn(int offset_from_newest)
{
    if (!s_hist || s_hist_count <= 0) return nullptr;
    if (offset_from_newest < 0) offset_from_newest = 0;
    if (offset_from_newest >= s_hist_count) offset_from_newest = s_hist_count - 1;
    int idx = (s_hist_head - 1 - offset_from_newest + kMaxHistoryTurns * 2) % kMaxHistoryTurns;
    return &s_hist[idx];
}

/* Decode one UTF-8 codepoint; returns bytes consumed. */
static size_t utf8_next(const char *s, uint32_t *cp)
{
    const uint8_t c0 = static_cast<uint8_t>(s[0]);
    if (c0 < 0x80u) { *cp = c0; return 1u; }
    if ((c0 & 0xE0u) == 0xC0u && s[1]) {
        *cp = ((c0 & 0x1Fu) << 6) | (static_cast<uint8_t>(s[1]) & 0x3Fu);
        return 2u;
    }
    if ((c0 & 0xF0u) == 0xE0u && s[1] && s[2]) {
        *cp = ((c0 & 0x0Fu) << 12) |
              ((static_cast<uint8_t>(s[1]) & 0x3Fu) << 6) |
              (static_cast<uint8_t>(s[2]) & 0x3Fu);
        return 3u;
    }
    if ((c0 & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {
        *cp = ((c0 & 0x07u) << 18) |
              ((static_cast<uint8_t>(s[1]) & 0x3Fu) << 12) |
              ((static_cast<uint8_t>(s[2]) & 0x3Fu) << 6) |
              (static_cast<uint8_t>(s[3]) & 0x3Fu);
        return 4u;
    }
    *cp = c0;
    return 1u;
}

/* Paginate UTF-8 reply text cleanly into `max_lines` per page for `width_px` using `font`.
 * Copies the requested `page` into `out` and returns total number of pages. */
static int paginate_reply(const char *text, FontId font, int width_px, int max_lines,
                          int page, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return 1;
    out[0] = '\0';
    if (!text || !text[0] || max_lines < 1 || width_px < 40) return 1;

    static constexpr int kMaxPages = 48;
    const char *starts[kMaxPages + 1] = {};
    int npages = 0;
    const char *p = text;

    while (*p && npages < kMaxPages) {
        starts[npages++] = p;
        int lines_used = 0;
        while (*p && lines_used < max_lines) {
            int line_w = 0;
            const char *line_start = p;
            while (*p) {
                if (*p == '\n') { ++p; break; }
                uint32_t cp = 0;
                size_t clen = utf8_next(p, &cp);
                char tmp[8] = {};
                memcpy(tmp, p, clen);
                int cw = text_width(font, tmp);
                if (cw <= 0) cw = (cp >= 0x80u) ? 22 : 10;
                if (line_w + cw > width_px && p > line_start) break;
                line_w += cw;
                p += clen;
            }
            ++lines_used;
        }
    }
    starts[npages] = p;
    if (npages < 1) npages = 1;
    if (page < 0) page = 0;
    if (page >= npages) page = npages - 1;
    size_t len = static_cast<size_t>(starts[page + 1] - starts[page]);
    if (len >= out_cap) {
        len = out_cap - 1;
        while (len > 0 && (static_cast<unsigned char>(starts[page][len]) & 0xC0u) == 0x80u) {
            --len;
        }
    }
    memcpy(out, starts[page], len);
    out[len] = '\0';
    return npages;
}

/* Lightweight NVS MRU personal phrase memory (top 3 short user prompts) */
static char s_mru[3][24] = {};
static size_t s_mru_count = 0;
static bool s_mru_loaded = false;

static void mru_load(void)
{
    if (s_mru_loaded) return;
    s_mru_loaded = true;
    s_mru_count = 0;
    nvs_handle_t h = 0;
    if (nvs_open("taurus_mru", NVS_READONLY, &h) == ESP_OK) {
        for (int i = 0; i < 3; ++i) {
            char key[8];
            snprintf(key, sizeof(key), "p%d", i);
            size_t len = sizeof(s_mru[0]);
            if (nvs_get_str(h, key, s_mru[s_mru_count], &len) == ESP_OK && s_mru[s_mru_count][0]) {
                ++s_mru_count;
            }
        }
        nvs_close(h);
    }
}

static void mru_record(const char *phrase)
{
    if (!phrase || !phrase[0]) return;
    size_t plen = strlen(phrase);
    if (plen < 3 || plen > 18) return; /* Only remember concise 1..6 CJK-char phrases */
    mru_load();
    int found = -1;
    for (size_t i = 0; i < s_mru_count; ++i) {
        if (strcmp(s_mru[i], phrase) == 0) { found = (int)i; break; }
    }
    if (found == 0) return;
    int top = (found > 0) ? found : (s_mru_count < 3 ? (int)s_mru_count++ : 2);
    for (int i = top; i > 0; --i) {
        memcpy(s_mru[i], s_mru[i - 1], sizeof(s_mru[0]));
    }
    snprintf(s_mru[0], sizeof(s_mru[0]), "%.23s", phrase);
    nvs_handle_t h = 0;
    if (nvs_open("taurus_mru", NVS_READWRITE, &h) == ESP_OK) {
        for (size_t i = 0; i < s_mru_count; ++i) {
            char key[16];
            snprintf(key, sizeof(key), "p%u", (unsigned)(i & 3u));
            nvs_set_str(h, key, s_mru[i]);
        }
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Refresh Quick Bar: 2-char context -> 1-char assoc -> smart punctuation when typing;
 * MRU personal prompts + Quick Prompts when idle. */
static void update_quick_bar(void)
{
    mru_load();
    s_bar_count = 0;
    s_bar_is_assoc = false;
    s_bar_has_voice_edit = false;
    const char *txt = s_kbd.text();
    const char *pre = s_kbd.preedit();
    if (txt && txt[0] && (!pre || !pre[0])) {
        const char *ctx[kMaxBarItems] = {};
        size_t cnt = taurus_phrase::lookupAssocContext(txt, ctx, kMaxBarItems, &s_sd_phrases, &s_ctx_learner);
        for (size_t i = 0; i < cnt && s_bar_count < kMaxBarItems; ++i) {
            snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", ctx[i]);
        }
        if (s_bar_count < kMaxBarItems) {
            char last_ch[8] = {};
            if (taurus_phrase::lastUtf8Char(txt, last_ch) >= 3) {
                char tmp[kMaxBarItems][16] = {};
                size_t c1 = taurus_phrase::lookupAssoc(last_ch, tmp, kMaxBarItems);
                for (size_t i = 0; i < c1 && s_bar_count < kMaxBarItems; ++i) {
                    bool dup = false;
                    for (size_t j = 0; j < s_bar_count; ++j) {
                        if (strcmp(s_bar_items[j], tmp[i]) == 0) { dup = true; break; }
                    }
                    if (!dup) snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.15s", tmp[i]);
                }
            }
        }
        /* Pad remaining slots with one-tap Traditional Chinese smart punctuation */
        static const char *const kSmartPunct[] = {"，", "。", "？", "！", "、"};
        for (size_t i = 0; i < 5 && s_bar_count < kMaxBarItems; ++i) {
            snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%s", kSmartPunct[i]);
        }
        s_bar_is_assoc = true;
        return;
    }
    /* Idle: if a recent voice STT transcript exists, offer 1-tap [帶入語音] for keyboard editing */
    if (s_last_heard[0] && s_bar_count < kMaxBarItems) {
        snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "帶入語音");
        s_bar_has_voice_edit = true;
    }
    if (s_nvs_qr_count == 0) load_nvs_quick_reply();
    if (s_nvs_qr_count > 0) {
        /* Custom quick_reply list from qr_set replaces MRU/SD/built-in defaults */
        for (size_t i = 0; i < s_nvs_qr_count && s_bar_count < kMaxBarItems; ++i) {
            bool dup = false;
            for (size_t j = 0; j < s_bar_count; ++j) {
                if (strcmp(s_bar_items[j], s_nvs_qr_items[i]) == 0) { dup = true; break; }
            }
            if (!dup) snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", s_nvs_qr_items[i]);
        }
    } else if (s_sd_prompt_count > 0) {
        for (size_t i = 0; i < s_mru_count && i < 2 && s_bar_count < kMaxBarItems; ++i) {
            snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", s_mru[i]);
        }
        for (size_t i = 0; i < s_sd_prompt_count && s_bar_count < kMaxBarItems; ++i) {
            bool dup = false;
            for (size_t j = 0; j < s_bar_count; ++j) {
                if (strcmp(s_bar_items[j], s_sd_prompts[i]) == 0) { dup = true; break; }
            }
            if (!dup) snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", s_sd_prompts[i]);
        }
    } else {
        for (size_t i = 0; i < s_mru_count && i < 2 && s_bar_count < kMaxBarItems; ++i) {
            snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", s_mru[i]);
        }
        const bool has_reply = (s_last_captured_reply && s_last_captured_reply[0] != '\0');
        const char *const *qlist = has_reply ? taurus_phrase::kQuickPromptsReply : taurus_phrase::kQuickPromptsIdle;
        const size_t qcnt = has_reply ? taurus_phrase::kQuickPromptReplyCount : taurus_phrase::kQuickPromptIdleCount;
        for (size_t i = 0; i < qcnt && s_bar_count < kMaxBarItems; ++i) {
            bool dup = false;
            for (size_t j = 0; j < s_bar_count; ++j) {
                if (strcmp(s_bar_items[j], qlist[i]) == 0) { dup = true; break; }
            }
            if (!dup) snprintf(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), "%.23s", qlist[i]);
        }
    }
    s_bar_is_assoc = false;
}

static char bopomofo_cp_to_daqian(uint32_t cp)
{
    switch (cp) {
        case 0x3105: return '1'; case 0x3106: return 'q'; case 0x3107: return 'a'; case 0x3108: return 'z';
        case 0x3109: return '2'; case 0x310A: return 'w'; case 0x310B: return 's'; case 0x310C: return 'x';
        case 0x310D: return 'e'; case 0x310E: return 'd'; case 0x310F: return 'c';
        case 0x3110: return 'r'; case 0x3111: return 'f'; case 0x3112: return 'v';
        case 0x3113: return '5'; case 0x3114: return 't'; case 0x3115: return 'g'; case 0x3116: return 'b';
        case 0x3117: return 'y'; case 0x3118: return 'h'; case 0x3119: return 'n';
        case 0x311A: return '8'; case 0x311B: return 'i'; case 0x311C: return 'k'; case 0x311D: return ',';
        case 0x311E: return '9'; case 0x311F: return 'o'; case 0x3120: return 'l'; case 0x3121: return '.';
        case 0x3122: return '0'; case 0x3123: return 'p'; case 0x3124: return ';'; case 0x3125: return '/';
        case 0x3126: return '-'; case 0x3127: return 'u'; case 0x3128: return 'j'; case 0x3129: return 'm';
        case 0x02C7: return '3'; case 0x02CB: return '4'; case 0x02CA: return '6'; case 0x02D9: return '7';
        default: return 0;
    }
}

struct FreeInkUiAdapter {
    freeink::ui::DisplayTarget *t;

    void fillRect(int x, int y, int w, int h, uint8_t tone) const
    {
        if (!t || w <= 0 || h <= 0) return;
        /* Pure white for G0/G1 backgrounds (zero muddy 1-bit checkerboard dither), solid black for G2/G3 */
        const Color col = (tone >= sticky_ui_theme::G1) ? Color::White : Color::Black;
        t->fill(Rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h}, Paint::solid(col));
    }

    void drawRect(int x, int y, int w, int h, uint8_t tone) const
    {
        if (!t || w <= 0 || h <= 0) return;
        t->stroke(Rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h}, Paint::solid(tone_to_color(tone)), 1);
    }

    void drawLine(int x0, int y0, int x1, int y1, uint8_t tone) const
    {
        if (!t) return;
        const Paint p = Paint::solid(tone_to_color(tone));
        int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
        int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        for (;;) {
            t->fill(Rect{(int16_t)x0, (int16_t)y0, 2, 2}, p);
            if (x0 == x1 && y0 == y1) break;
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }

    void drawBopomofoGlyph(int x, int y, char daqianKey, uint8_t tone) const
    {
        const auto *g = sticky_bopomofo::findByDaqianKey(daqianKey);
        if (!g || !t) return;
        const Paint p = Paint::solid(tone_to_color(tone));
        const int stride = (g->w + 7) / 8;
        const uint8_t *bmp = sticky_bopomofo::kBitmap + g->offset;
        for (int row = 0; row < g->h; ++row) {
            const uint8_t *rptr = bmp + row * stride;
            int col = 0;
            while (col < g->w) {
                if ((rptr[col >> 3] >> (7 - (col & 7))) & 1u) {
                    int start = col;
                    while (col < g->w && ((rptr[col >> 3] >> (7 - (col & 7))) & 1u)) ++col;
                    t->fill(Rect{(int16_t)(x + start), (int16_t)(y + row),
                                 (int16_t)(col - start), 1}, p);
                } else {
                    ++col;
                }
            }
        }
    }

    int measureMixedWidth(const char *s, bool large = false) const
    {
        if (!s || !*s) return 0;
        const FontId fid = large ? FONT_M20 : FONT_M16;
        int w = 0;
        const char *p = s;
        while (*p) {
            uint32_t cp = 0;
            size_t n = utf8_next(p, &cp);
            if (bopomofo_cp_to_daqian(cp) != 0) {
                w += 19;
            } else {
                char tmp[8] = {};
                memcpy(tmp, p, n);
                w += text_width(fid, tmp);
            }
            p += n;
        }
        return w;
    }

    void drawText(int x, int y, bool large, uint8_t tone, const char *s) const
    {
        if (!s || !*s || !t) return;
        const FontId fid = large ? FONT_M20 : FONT_M16;
        const int slot_h = large ? 28 : 22;
        const int fh = line_height(fid);
        const int ty = y + (slot_h - fh) / 2;
        const int by = y + (slot_h - 18) / 2;
        const Color col = tone_to_color(tone);
        int cx = x;
        const char *p = s;
        while (*p) {
            uint32_t cp = 0;
            size_t n = utf8_next(p, &cp);
            char dk = bopomofo_cp_to_daqian(cp);
            if (dk != 0) {
                drawBopomofoGlyph(cx, by, dk, tone);
                cx += 19;
            } else {
                char tmp[8] = {};
                memcpy(tmp, p, n);
                draw_text(cx, ty, fid, tmp, col);
                cx += text_width(fid, tmp);
            }
            p += n;
        }
    }

    /* sticky_keyboard.h passes top-Y of a 28px (large) or 22px (small) glyph box */
    void drawCenteredText(int cx, int y, bool large, uint8_t tone, const char *s) const
    {
        if (!s || !*s) return;
        const int w = measureMixedWidth(s, large);
        drawText(cx - w / 2, y, large, tone, s);
    }
};

struct HwCloudReq {
    char payload[4096];
    char lan_payload[3600];
    char lan_url[192];
    char resp[2048];
    size_t resp_len;
    bool resp_truncated;
};

static void load_hw_lan_url(char *out, size_t cap)
{
    out[0] = '\0';
    nvs_handle_t h = 0;
    if (nvs_open("taurus_ime", NVS_READONLY, &h) == ESP_OK) {
        size_t len = cap;
        if (nvs_get_str(h, "hw_url", out, &len) != ESP_OK) out[0] = '\0';
        nvs_close(h);
    }
}

static esp_err_t hw_http_evt(esp_http_client_event_t *evt)
{
    auto *req = static_cast<HwCloudReq *>(evt->user_data);
    if (evt->event_id == HTTP_EVENT_ON_DATA && req && evt->data && evt->data_len > 0) {
        size_t avail = (req->resp_len < sizeof(req->resp) - 1) ? (sizeof(req->resp) - 1 - req->resp_len) : 0;
        size_t cp = (size_t)evt->data_len < avail ? (size_t)evt->data_len : avail;
        if (cp < (size_t)evt->data_len) {
            req->resp_truncated = true;
        }
        if (cp > 0) {
            memcpy(req->resp + req->resp_len, evt->data, cp);
            req->resp_len += cp;
            req->resp[req->resp_len] = '\0';
        }
    }
    return ESP_OK;
}

static void hw_cloud_task(void *arg)
{
    auto *req = static_cast<HwCloudReq *>(arg);
    bool ok = false;
    bool from_lan = false;

    /* 1. Optional LAN Pi endpoint first (e.g. http://192.168.x.x:8080/api/handwriting/recognize) */
    const bool valid_lan_scheme = (strncmp(req->lan_url, "http://", 7) == 0 ||
                                   strncmp(req->lan_url, "https://", 8) == 0);
    if (valid_lan_scheme && req->lan_payload[0]) {
        req->resp_len = 0;
        req->resp[0] = '\0';
        req->resp_truncated = false;
        esp_http_client_config_t lcfg = {};
        lcfg.url = req->lan_url;
        lcfg.method = HTTP_METHOD_POST;
        lcfg.timeout_ms = 1500;
        lcfg.disable_auto_redirect = true;
        lcfg.event_handler = hw_http_evt;
        lcfg.user_data = req;
        esp_http_client_handle_t lc = esp_http_client_init(&lcfg);
        if (lc) {
            esp_http_client_set_header(lc, "Content-Type", "application/json");
            esp_http_client_set_post_field(lc, req->lan_payload, (int)strlen(req->lan_payload));
            if (esp_http_client_perform(lc) == ESP_OK &&
                esp_http_client_get_status_code(lc) == 200 && req->resp_len > 0 && !req->resp_truncated) {
                ok = true;
                from_lan = true;
            }
            esp_http_client_cleanup(lc);
        }
    }

    /* 2. Fallback to Google Input Tools zh_TW cloud */
    if (!ok) {
        req->resp_len = 0;
        req->resp[0] = '\0';
        req->resp_truncated = false;
        esp_http_client_config_t cfg = {};
        cfg.url = "https://inputtools.google.com/request?ime=handwriting&app=mobilesearch&cs=1&oe=UTF-8";
        cfg.method = HTTP_METHOD_POST;
        cfg.timeout_ms = kCloudHwTimeoutMs; /* 2.5s strict timeout so touch never stalls */
        cfg.disable_auto_redirect = true;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.event_handler = hw_http_evt;
        cfg.user_data = req;

        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client) {
            esp_http_client_set_header(client, "Content-Type", "application/json");
            esp_http_client_set_post_field(client, req->payload, (int)strlen(req->payload));
            if (esp_http_client_perform(client) == ESP_OK &&
                esp_http_client_get_status_code(client) == 200 && req->resp_len > 0 && !req->resp_truncated) {
                ok = true;
            }
            esp_http_client_cleanup(client);
        }
    }

    if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        bool parsed_cloud = false;
        if (ok) {
            const char *p = nullptr;
            if (from_lan) {
                const char *ck = strstr(req->resp, "\"candidates\"");
                if (ck) p = strchr(ck, '[');
            } else {
                p = strstr(req->resp, "[[[");
                if (p) p = strchr(p + 3, '[');
            }
            if (p) {
                char cands[sticky_handwriting::kMaxCands][16] = {};
                const char *ptrs[sticky_handwriting::kMaxCands] = {};
                size_t cnt = 0;
                ++p;
                while (*p && *p != ']' && cnt < sticky_handwriting::kMaxCands) {
                    while (*p && *p != '"' && *p != ']') ++p;
                    if (*p != '"') break;
                    ++p;
                    size_t len = 0;
                    while (*p && *p != '"') {
                        if (*p == '\\' && p[1]) ++p;
                        if (len + 1 < sizeof(cands[0])) cands[cnt][len++] = *p;
                        ++p;
                    }
                    cands[cnt][len] = '\0';
                    if (len > 0) { ptrs[cnt] = cands[cnt]; ++cnt; }
                    if (*p == '"') ++p;
                }
                if (cnt > 0) {
                    s_hw.setCandidates(ptrs, cnt);
                    parsed_cloud = true;
                }
            }
        }
        if (parsed_cloud) {
            s_hw_status.store((uint8_t)HwNetStatus::CloudOk);
        } else {
            ESP_LOGW(TAG, "Cloud handwriting timeout/offline, using local $1 fallback");
            s_hw.recognizeOffline();
            s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        }
        xSemaphoreGive(s_hw_mutex);
    } else {
        ESP_LOGW(TAG, "hw_cloud_task mutex timeout; clearing busy flag");
    }
    s_hw_busy.store(false);
    s_hw_dirty.store(true);

    free(req);
    vTaskDelete(nullptr);
}

static void start_cloud_handwriting(int padW, int padH)
{
    if (s_hw_busy.exchange(true)) return;
    HwCloudReq *req = static_cast<HwCloudReq *>(calloc(1, sizeof(HwCloudReq)));
    if (!req) {
        s_hw_busy.store(false);
        s_hw.recognizeOffline();
        s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        return;
    }
    s_hw.formatInkJson(req->lan_payload, sizeof(req->lan_payload), padW, padH);
    load_hw_lan_url(req->lan_url, sizeof(req->lan_url));
    const char *ink_arr = strstr(req->lan_payload, "\"ink\":");
    if (!ink_arr) {
        free(req);
        s_hw_busy.store(false);
        s_hw.recognizeOffline();
        s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        return;
    }
    ink_arr += 6;
    size_t arr_len = strlen(ink_arr);
    if (arr_len > 0 && ink_arr[arr_len - 1] == '}') arr_len--;
    snprintf(req->payload, sizeof(req->payload),
             "{\"options\":\"enable_pre_space\",\"requests\":[{\"writing_guide\":{"
             "\"writing_area_width\":%d,\"writing_area_height\":%d},\"ink\":%.*s,"
             "\"language\":\"zh_TW\"}]}",
             padW, padH, (int)arr_len, ink_arr);
    if (!req->lan_url[0]) req->lan_payload[0] = '\0';

    s_hw_status.store((uint8_t)HwNetStatus::CloudBusy);
    s_hw_dirty.store(true);
    if (xTaskCreateWithCaps(hw_cloud_task, "hw_zh_tw", 6144, req, 3, nullptr,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
        xTaskCreate(hw_cloud_task, "hw_zh_tw", 6144, req, 3, nullptr) != pdPASS) {
        s_hw_busy.store(false);
        s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        free(req);
        s_hw.recognizeOffline();
    }
}

static void send_prompt_to_muse(const char *txt)
{
    if (!txt || !txt[0]) return;
    snprintf(s_last_sent, sizeof(s_last_sent), "%.191s", txt);
    if (char *lb = ensure_last_reply_buf()) lb[0] = '\0';
    mru_record(txt);
    s_ctx_learner.learnSentMessage(txt);
    history_push_user(txt);
    s_hist_mode = false;
    s_reply_page = 0;
    char *heap_txt = strdup(txt);
    if (heap_txt) {
        ESP_LOGI(TAG, "Sending text turn (%u bytes)", (unsigned)strlen(heap_txt));
        muse_chat_ui_text_turn(heap_txt);
    }
}

static void ensure_init(void)
{
    if (s_inited) return;
    s_inited = true;
    if (!s_hw_mutex) s_hw_mutex = xSemaphoreCreateMutex();
    if (!s_hist) {
        s_hist = static_cast<ChatTurn *>(
            heap_caps_calloc(kMaxHistoryTurns, sizeof(ChatTurn), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s_hist) s_hist = static_cast<ChatTurn *>(calloc(kMaxHistoryTurns, sizeof(ChatTurn)));
        history_load_disk();
        if (s_hist_count > 0) {
            const ChatTurn *latest = history_get_turn(0);
            if (latest) {
                if (latest->user_text[0]) strlcpy(s_last_sent, latest->user_text, sizeof(s_last_sent));
                if (latest->reply_text[0]) { if (char *lb = ensure_last_reply_buf()) strlcpy(lb, latest->reply_text, kReplyBufSz); }
            }
        }
    }
    /* Sync embedded Zhuyin dict into shared /storage LittleFS partition if absent */
    {
#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
        const size_t dict_len = static_cast<size_t>(sticky_zhuyin_dict_bin_end - sticky_zhuyin_dict_bin_start);
        uint8_t magic[4] = {};
        if (!sticky_flash_assets::readZhuyinDict(magic, sizeof(magic)) || memcmp(magic, "ZYD1", 4) != 0) {
            if (sticky_flash_assets::writeZhuyinDict(sticky_zhuyin_dict_bin_start, dict_len)) {
                ESP_LOGI(TAG, "Mirrored shared Zhuyin dict (%u B) to /storage LittleFS", (unsigned)dict_len);
            }
        }
#else
        sticky_flash_assets::ensureDirs();
#endif
        nvs_handle_t nh = 0;
        if (nvs_open("sticky_boot", NVS_READWRITE, &nh) == ESP_OK) {
            uint8_t loc = 0;
            if (nvs_get_u8(nh, "locale", &loc) != ESP_OK) {
                nvs_set_u8(nh, "locale", 0);
                nvs_commit(nh);
            }
            nvs_close(nh);
        }
    }
    s_kbd.init((int16_t)g_w, (int16_t)g_h, nullptr, nullptr);
    s_kbd.setAllowHandwriting(true);
    s_kbd.setLayer(sticky_keyboard::Layer::Zhuyin);
    update_quick_bar();
}

static bool sd_read_zhuyin_dict(uint8_t *dst, size_t maxBytes, size_t *outLen)
{
    static const char *const kDictPaths[] = {
        "/sdcard/sticky/sticky_zhuyin_dict.bin",
        "/sdcard/sticky_zhuyin_dict.bin",
    };
    for (const char *path : kDictPaths) {
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); continue; }
        long sz = ftell(fp);
        if (sz > 24 && static_cast<size_t>(sz) <= maxBytes && fseek(fp, 0, SEEK_SET) == 0) {
            size_t got = fread(dst, 1, static_cast<size_t>(sz), fp);
            bool rerr = ferror(fp) != 0;
            fclose(fp);
            if (!rerr && got == static_cast<size_t>(sz)) {
                if (outLen) *outLen = got;
                ESP_LOGI(TAG, "Loaded SD Zhuyin dict: %s (%u B)", path, (unsigned)got);
                return true;
            }
        } else {
            fclose(fp);
        }
    }
    return false;
}

static void load_keyboard_resources(void)
{
    if (s_kbd_res_loaded) return;
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool dict_ok = s_dict.isLoadedFromBinary();
    if (!dict_ok)
    {
        uint8_t *sdBuf = static_cast<uint8_t *>(
            heap_caps_malloc(sticky_keyboard::ZhuyinDict::kMaxDictBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (sdBuf) {
            size_t sdLen = 0;
            if (sd_read_zhuyin_dict(sdBuf, sticky_keyboard::ZhuyinDict::kMaxDictBytes, &sdLen)) {
                dict_ok = s_dict.loadFromBuffer(sdBuf, sdLen);
            }
            heap_caps_free(sdBuf);
        }
    }
    if (!dict_ok) {
        uint8_t *lfsBuf = nullptr;
        size_t lfsLen = 0;
        if (sticky_flash_assets::loadFileToPsram(sticky_flash_assets::kZhuyinDictPath, &lfsBuf, &lfsLen,
                                                 sticky_keyboard::ZhuyinDict::kMaxDictBytes)) {
            dict_ok = s_dict.loadFromBuffer(lfsBuf, lfsLen);
            sticky_flash_assets::freePsramBuf(lfsBuf);
        }
#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
        if (!dict_ok) {
            const size_t dict_len = static_cast<size_t>(sticky_zhuyin_dict_bin_end - sticky_zhuyin_dict_bin_start);
            dict_ok = s_dict.loadFromBuffer(sticky_zhuyin_dict_bin_start, dict_len);
        }
#endif
    }
    if (s_sd_phrases.loadFromSdCard()) {
        ESP_LOGI(TAG, "Loaded SD expanded phrase dict (%u entries)", (unsigned)s_sd_phrases.entryCount());
    }
    /* Restore NVS learned MRU + context words */
    nvs_handle_t h = 0;
    if (nvs_open("taurus_ime", NVS_READONLY, &h) == ESP_OK) {
        static constexpr size_t kNvsLearnBufCap = 2048;
        char *buf = static_cast<char *>(heap_caps_calloc(1, kNvsLearnBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf) buf = static_cast<char *>(calloc(1, kNvsLearnBufCap));
        if (buf) {
            size_t len = kNvsLearnBufCap;
            if (nvs_get_str(h, "mru_v2", buf, &len) == ESP_OK && buf[0]) s_kbd.importMru(buf);
            buf[0] = '\0';
            len = kNvsLearnBufCap;
            if (nvs_get_str(h, "ctx_v1", buf, &len) == ESP_OK && buf[0]) s_ctx_learner.importCsv(buf);
            heap_caps_free(buf);
        }
        nvs_close(h);
    }
    s_kbd.setDict(dict_ok ? &s_dict : nullptr);
    s_kbd.setPhraseStores(&s_sd_phrases, &s_ctx_learner);
    s_kbd.setFuzzyToneEnabled(sticky_settings_kb_fuzzy_tone());
    s_kbd.setCandidateCount(sticky_settings_kb_cand_count());
    s_sd_prompt_count = 0;
    if (FILE *qf = fopen("/sdcard/sticky/quick_prompts.txt", "r")) {
        char line[64]{};
        while (s_sd_prompt_count < kMaxBarItems && fgets(line, sizeof(line), qf)) {
            size_t ll = strlen(line);
            while (ll > 0 && (line[ll - 1] == '\n' || line[ll - 1] == '\r' || line[ll - 1] == ' ')) {
                line[--ll] = '\0';
            }
            if (ll > 0) {
                snprintf(s_sd_prompts[s_sd_prompt_count++], sizeof(s_sd_prompts[0]), "%.23s", line);
            }
        }
        fclose(qf);
    }
    if (!s_viterbi_ime.isLoaded()) {
        if (s_viterbi_ime.loadFromSdOrStorage()) {
            ESP_LOGI(TAG, "Loaded Viterbi IME v2 into PSRAM (%u entries)",
                     (unsigned)s_viterbi_ime.entryCount());
        }
        s_kbd.setViterbiIme(s_viterbi_ime.isLoaded() ? &s_viterbi_ime : nullptr);
    }
    s_kbd_res_loaded = true;
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Keyboard PSRAM loaded (free %u -> %u B)", (unsigned)psram_before, (unsigned)psram_after);
}

static void unload_keyboard_resources(void)
{
    if (!s_kbd_res_loaded) return;
    nvs_handle_t h = 0;
    if (sticky_settings_kb_learning() && nvs_open("taurus_ime", NVS_READWRITE, &h) == ESP_OK) {
        static constexpr size_t kNvsLearnBufCap = 2048;
        char *buf = static_cast<char *>(heap_caps_calloc(1, kNvsLearnBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf) buf = static_cast<char *>(calloc(1, kNvsLearnBufCap));
        if (buf) {
            if (s_kbd.exportMru(buf, kNvsLearnBufCap) > 0) nvs_set_str(h, "mru_v2", buf);
            if (s_ctx_learner.exportCsv(buf, kNvsLearnBufCap) > 0) nvs_set_str(h, "ctx_v1", buf);
            heap_caps_free(buf);
        }
        nvs_commit(h);
        nvs_close(h);
    }
    s_kbd.setDict(nullptr);
    s_kbd.setPhraseStores(nullptr, nullptr);
    s_kbd.setViterbiIme(nullptr);
    /* Keep sharedZhuyinDict() and sharedIme() resident across Chat & Toolbox */
    s_sd_phrases.unload();
    s_kbd_res_loaded = false;
    ESP_LOGI(TAG, "Keyboard PSRAM unloaded (free %u B)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

void taurus_chat_open(void)
{
    s_unread_ext_count.store(0);
    ensure_init();
    load_keyboard_resources();
    s_open = true;
    s_kbd_collapsed = false;
    s_voice_active = false;
    s_hist_mode = false;
    s_pressed_rect.valid = false;
    s_bs_down = false;
    s_partial_count = 0;
    s_last_activity_us = esp_timer_get_time();
    navigation_changed();
    request_draw();
}

void taurus_chat_open_reader(void)
{
    s_unread_ext_count.store(0);
    ensure_init();
    s_open = true;
    s_kbd_collapsed = true;
    unload_keyboard_resources();
    s_voice_active = false;
    s_hist_mode = false;
    s_pressed_rect.valid = false;
    s_bs_down = false;
    s_reply_page = 0;
    s_partial_count = 0;
    s_last_activity_us = esp_timer_get_time();
    navigation_changed();
    request_draw();
}

void taurus_chat_close(void)
{
    sd_archive_latest_if_ready();
    if (s_voice_active) {
        muse_input_touch_talk(false);
        s_voice_active = false;
    }
    if (s_hist && s_hist_count > 0) {
        hist_lock();
        int idx = (s_hist_head - 1 - (s_hist_mode ? s_hist_view_idx : 0) + kMaxHistoryTurns * 2) % kMaxHistoryTurns;
        if (s_hist[idx].flags & kFlagUnread) {
            s_hist[idx].flags &= ~kFlagUnread;
            history_save_disk();
        }
        hist_unlock();
    }
    s_push_card_active = false;
    s_push_expire_us = 0;
    s_open = false;
    s_hist_mode = false;
    s_pressed_rect.valid = false;
    s_bs_down = false;
    unload_keyboard_resources();
    navigation_changed();
    request_draw();
}

bool taurus_chat_is_open(void) { return s_open; }

bool taurus_chat_in_handwriting(void)
{
    return s_open && s_kbd.layer() == sticky_keyboard::Layer::Handwriting;
}

bool taurus_chat_want_hold_tick(void)
{
    return s_open && s_bs_down;
}

void taurus_chat_screen(Screen &screen, const char *muse_state, const char *muse_caption, bool thinking)
{
    (void)screen;
    ensure_init();
    freeink::ui::DisplayTarget *t = target();
    if (!t) return;

    s_last_thinking = thinking;
    {
        char *pending = static_cast<char *>(heap_caps_malloc(kReplyBufSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!pending) pending = static_cast<char *>(malloc(kReplyBufSz));
        char ulabel[64] = {};
        bool has_pending = false;
        portENTER_CRITICAL(&s_pending_mux);
        if (pending && s_pending_reply_dirty && s_pending_reply && s_pending_reply[0]) {
            strlcpy(pending, s_pending_reply, kReplyBufSz);
            strlcpy(ulabel, s_pending_user_label, sizeof(ulabel));
            s_pending_user_label[0] = '\0';
            s_pending_auto_open = false;
            s_pending_reply_dirty = false;
            has_pending = true;
        }
        portEXIT_CRITICAL(&s_pending_mux);
        if (has_pending) {
            history_update_latest_reply(pending, ulabel[0] ? ulabel : nullptr);
        } else if (muse_caption && muse_caption[0]) {
            history_update_latest_reply(muse_caption);
        }
        free(pending);
    }

    if (!s_kbd_collapsed && !s_kbd_res_loaded) load_keyboard_resources();
    s_kbd.setOrientation((int16_t)g_w, (int16_t)g_h);
    update_quick_bar();
    const auto &lm = s_kbd.layout();
    const bool landscape = (g_w > g_h);
    const int hdr_h = landscape ? 48 : 58;
    const int input_h = landscape ? 42 : 52;
    const int qbar_h = landscape ? 34 : 44;
    const int input_y = lm.candidateBarRect.y - input_h - 2;
    const int qbar_y = input_y - qbar_h - 2;
    const int collapsed_bar_h = 48;
    const int chat_y = hdr_h + 4;
    const int chat_h = s_kbd_collapsed
                           ? (g_h - collapsed_bar_h - chat_y - 4)
                           : (qbar_y - chat_y - 4);
    const Paint black = Paint::solid(Color::Black);
    const Paint white = Paint::solid(Color::White);
    const Paint light = Paint::solid(Color::White);
    const int lh16 = line_height(FONT_M16);
    const int lh20 = line_height(FONT_M20);

    /* 1. Minimal Frameless Header: Bold 24-28px Vector Icons */
    t->fill(Rect{0, 0, (int16_t)g_w, (int16_t)hdr_h}, white);
    t->fill(Rect{0, (int16_t)(hdr_h - 1), (int16_t)g_w, 1}, black);
    const int hcy = hdr_h / 2;
    /* Bold Vector Left-Arrow icon for Back */
    t->line(freeink::ui::Point{30, (int16_t)(hcy - 11)}, freeink::ui::Point{15, (int16_t)hcy}, 3, black);
    t->line(freeink::ui::Point{15, (int16_t)hcy}, freeink::ui::Point{30, (int16_t)(hcy + 11)}, 3, black);
    t->fill(Rect{17, (int16_t)(hcy - 1), 24, 3}, black);

    const char *hdr_title = nullptr;
    if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting) {
        uint8_t st = s_hw_status.load();
        if (st == (uint8_t)HwNetStatus::CloudBusy) hdr_title = "手寫(辨識中)";
        else if (st == (uint8_t)HwNetStatus::OfflineFallback) hdr_title = "手寫(離線)";
        else hdr_title = "手寫";
    } else if (s_hist_mode) {
        hdr_title = "歷史";
    }
    if (hdr_title) {
        draw_text(58, (hdr_h - lh20) / 2, FONT_M20, hdr_title, Color::Black);
    }

    const int btn_y = 6;
    const int btn_h = hdr_h - 12;

    /* Handwriting 1-2 Stroke InputMode Toggle Pill (自動 / 中文 / 英數) */
    if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting) {
        const auto hw_mode = s_hw.inputMode();
        const bool locked = (hw_mode != sticky_handwriting::InputMode::Auto);
        const char *mode_lbl = (hw_mode == sticky_handwriting::InputMode::ForceChinese) ? "中文"
                             : (hw_mode == sticky_handwriting::InputMode::ForceAlnum)   ? "英數"
                                                                                        : "自動";
        Rect mode_btn{(int16_t)(g_w - 304), (int16_t)btn_y, 74, (int16_t)btn_h};
        if (locked) {
            t->fill(mode_btn, black);
        } else {
            t->stroke(mode_btn, black, 2, 6);
        }
        draw_text_centered(mode_btn.x + mode_btn.width / 2,
                           btn_y + (btn_h - lh20) / 2, FONT_M20, mode_lbl,
                           locked ? Color::White : Color::Black);
    }

    /* History Clock Icon (22x22) + Count (FONT_M20) */
    Rect hist_btn{(int16_t)(g_w - 224), (int16_t)btn_y, 72, (int16_t)btn_h};
    if (s_hist_mode) t->fill(hist_btn, black);
    const Paint h_fg = s_hist_mode ? white : black;
    const Color h_col = s_hist_mode ? Color::White : Color::Black;
    const int hcx = hist_btn.x + 22;
    t->stroke(Rect{(int16_t)(hcx - 11), (int16_t)(hcy - 11), 22, 22}, h_fg, 2, 11);
    t->fill(Rect{(int16_t)(hcx - 1), (int16_t)(hcy - 7), 2, 8}, h_fg);
    t->fill(Rect{(int16_t)(hcx - 1), (int16_t)hcy, 7, 2}, h_fg);
    char hist_lbl[16];
    snprintf(hist_lbl, sizeof(hist_lbl), "%d", s_hist_count);
    draw_text(hcx + 15, btn_y + (btn_h - lh20) / 2, FONT_M20, hist_lbl, h_col);
    t->fill(Rect{(int16_t)(g_w - 149), 12, 1, (int16_t)(hdr_h - 24)}, black);

    /* Bold Microphone Vector Icon */
    Rect voice_btn{(int16_t)(g_w - 146), (int16_t)btn_y, 68, (int16_t)btn_h};
    if (s_voice_active) t->fill(voice_btn, black);
    const Paint v_fg = s_voice_active ? white : black;
    const int vcx = voice_btn.x + voice_btn.width / 2;
    t->stroke(Rect{(int16_t)(vcx - 6), (int16_t)(hcy - 13), 12, 17}, v_fg, 2, 6);
    t->fill(Rect{(int16_t)(vcx - 10), (int16_t)(hcy + 1), 2, 6}, v_fg);
    t->fill(Rect{(int16_t)(vcx + 8), (int16_t)(hcy + 1), 2, 6}, v_fg);
    t->fill(Rect{(int16_t)(vcx - 9), (int16_t)(hcy + 6), 18, 2}, v_fg);
    t->fill(Rect{(int16_t)(vcx - 1), (int16_t)(hcy + 8), 2, 5}, v_fg);
    t->fill(Rect{(int16_t)(vcx - 7), (int16_t)(hcy + 12), 14, 2}, v_fg);
    t->fill(Rect{(int16_t)(g_w - 75), 12, 1, (int16_t)(hdr_h - 24)}, black);

    /* Bold Trash Can Vector Icon for Clear */
    Rect clr_btn{(int16_t)(g_w - 72), (int16_t)btn_y, 64, (int16_t)btn_h};
    const int ccx = clr_btn.x + clr_btn.width / 2;
    t->fill(Rect{(int16_t)(ccx - 5), (int16_t)(hcy - 12), 10, 3}, black);
    t->fill(Rect{(int16_t)(ccx - 11), (int16_t)(hcy - 9), 22, 2}, black);
    t->stroke(Rect{(int16_t)(ccx - 8), (int16_t)(hcy - 6), 16, 18}, black, 2);
    t->fill(Rect{(int16_t)(ccx - 3), (int16_t)(hcy - 2), 2, 10}, black);
    t->fill(Rect{(int16_t)(ccx + 1), (int16_t)(hcy - 2), 2, 10}, black);

    /* 2. Conversation & Muse Reply Area (22px Noto Sans CJK TC + Manual Pagination + History) */
    if (chat_h >= 36) {
        const char *shown_user = s_last_sent;
        const bool is_live_reply = (muse_caption && muse_caption[0] && !is_transient_caption(muse_caption));
        const char *shown_reply = nullptr;
        if (thinking) {
            shown_reply = is_live_reply ? muse_caption : "Muse 思考中...";
        } else if (s_last_captured_reply && s_last_captured_reply[0]) {
            shown_reply = s_last_captured_reply;
        } else if (is_live_reply) {
            shown_reply = muse_caption;
        } else {
            const bool is_ready = (!muse_state || !muse_state[0] || strcasecmp(muse_state, "READY") == 0 || strcasecmp(muse_state, "IDLE") == 0);
            shown_reply = is_ready ? "點下方指令、按麥克風或輸入提問" : muse_state;
        }
        if (s_hist_mode && s_hist_count > 0) {
            const ChatTurn *turn = history_get_turn(s_hist_view_idx);
            if (turn) {
                shown_user = turn->user_text;
                shown_reply = turn->reply_text[0] ? turn->reply_text : "(等待回覆或無回覆紀錄)";
            }
        }

        /* Reset page index when reply text changes */
        char sig[48];
        snprintf(sig, sizeof(sig), "%d:%u:%.24s", s_hist_mode ? s_hist_view_idx : -1,
                 (unsigned)strlen(shown_reply), shown_reply);
        if (strcmp(sig, s_paged_reply_sig) != 0) {
            snprintf(s_paged_reply_sig, sizeof(s_paged_reply_sig), "%s", sig);
            s_reply_page = 0;
        }

        int cy = chat_y + 2;
        const int subbar_h = 26;
        /* Identify active turn metadata (source, timestamp, layout, title) */
        const ChatTurn *active_turn = nullptr;
        if (s_hist && s_hist_count > 0) {
            active_turn = history_get_turn(s_hist_mode ? s_hist_view_idx : 0);
        }
        const bool is_push_turn = active_turn && (active_turn->source == kSrcPushText || active_turn->source == kSrcPushImage);
        const uint8_t turn_layout = (active_turn && active_turn->source == kSrcPushText) ? active_turn->layout : 0;

        /* Sub-bar: Source icon + timestamp + prompt/title on left */
        {
            char ts_buf[64] = "";
            if (active_turn && active_turn->ts > 1700000000LL) {
                time_t tt = (time_t)active_turn->ts;
                struct tm ltm{};
                int64_t _ums = 0; int16_t _off_min = 480; uint8_t _fl = 0; muse_clock_get(&_ums, &_off_min, &_fl); time_t _lt = tt + (time_t)_off_min * 60; gmtime_r(&_lt, &ltm);
                snprintf(ts_buf, sizeof(ts_buf), "%02u/%02u %02u:%02u ",
                         (unsigned)(ltm.tm_mon + 1) % 100u, (unsigned)ltm.tm_mday % 100u,
                         (unsigned)ltm.tm_hour % 100u, (unsigned)ltm.tm_min % 100u);
            }
            const char *src_tag = "我: ";
            if (active_turn && active_turn->source == kSrcPushText) {
                src_tag = (active_turn->flags & kFlagUrgent) ? "[緊急推播] " : "[推播] ";
            } else if (active_turn && active_turn->source == kSrcPushImage) {
                src_tag = "[推圖] ";
            }
            const char *lbl = (is_push_turn && active_turn->title[0]) ? active_turn->title : (shown_user ? shown_user : "");
            char uline[160];
            snprintf(uline, sizeof(uline), "%.24s%.24s%.44s", src_tag, ts_buf, lbl);
            draw_text(10, cy + 4, FONT_M16, uline, Color::Black);
        }

        /* Paginate reply using 22px Noto Sans CJK TC (FONT_M20) */
        int reply_y = cy + subbar_h + 2;
        int reply_x = 12;
        int reply_w = g_w - 24;
        int line_gap = 6;
        if (turn_layout == 1) {
            reply_y += 42;
            reply_x = 20;
            reply_w = g_w - 40;
        } else if (turn_layout == 2) {
            reply_y += 48;
            reply_x = 28;
            reply_w = g_w - 56;
            line_gap = 12;
        }
        const int avail_h = (chat_y + chat_h) - reply_y - (turn_layout > 0 ? 12 : 0);
        int max_lines = avail_h / (lh20 + line_gap);
        if (max_lines < 1) max_lines = 1;
        char *page_buf = static_cast<char *>(heap_caps_calloc(1, 2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!page_buf) page_buf = static_cast<char *>(calloc(1, 2048));
        if (page_buf) {
            s_reply_total_pages = paginate_reply(shown_reply, FONT_M20, reply_w, max_lines,
                                                 s_reply_page, page_buf, 2048);
        } else {
            s_reply_total_pages = 1;
        }
        if (s_reply_page >= s_reply_total_pages) s_reply_page = s_reply_total_pages - 1;

        /* Draw pagination & history navigation pills on right of sub-bar */
        int rx = g_w - 8;
        if (s_reply_total_pages > 1) {
            Rect next_r{(int16_t)(rx - 32), (int16_t)cy, 32, (int16_t)subbar_h};
            t->stroke(next_r, black, 1);
            draw_text_centered(next_r.x + 16, cy + 4, FONT_M16, ">", Color::Black);
            rx -= 36;

            char pg[32];
            snprintf(pg, sizeof(pg), "%d/%d", s_reply_page + 1, s_reply_total_pages);
            int pgw = text_width(FONT_M16, pg) + 8;
            draw_text_centered(rx - pgw / 2, cy + 4, FONT_M16, pg, Color::Black);
            rx -= pgw + 2;

            Rect prev_r{(int16_t)(rx - 32), (int16_t)cy, 32, (int16_t)subbar_h};
            t->stroke(prev_r, black, 1);
            draw_text_centered(prev_r.x + 16, cy + 4, FONT_M16, "<", Color::Black);
            rx -= 38;
        }
        if (s_hist_mode && s_hist_count > 1) {
            Rect older_r{(int16_t)(rx - 38), (int16_t)cy, 38, (int16_t)subbar_h};
            t->stroke(older_r, black, 1);
            draw_text_centered(older_r.x + 19, cy + 4, FONT_M16, "較舊", Color::Black);
            rx -= 42;

            Rect newer_r{(int16_t)(rx - 38), (int16_t)cy, 38, (int16_t)subbar_h};
            t->stroke(newer_r, black, 1);
            draw_text_centered(newer_r.x + 19, cy + 4, FONT_M16, "較新", Color::Black);
        }

        /* Draw Card / Big layout chrome */
        if (turn_layout == 1 && active_turn) {
            Rect card_r{10, (int16_t)(cy + subbar_h + 4), (int16_t)(g_w - 20), (int16_t)((chat_y + chat_h) - (cy + subbar_h + 8))};
            t->stroke(card_r, black, 2, 8);
            Rect hdr_r{10, (int16_t)(cy + subbar_h + 4), (int16_t)(g_w - 20), 34};
            t->fill(hdr_r, black);
            const char *ctitle = active_turn->title[0] ? active_turn->title : "Muse 通知卡片";
            draw_text(20, hdr_r.y + 6, FONT_M20, ctitle, Color::White);
        } else if (turn_layout == 2 && active_turn) {
            Rect big_r{12, (int16_t)(cy + subbar_h + 6), (int16_t)(g_w - 24), (int16_t)((chat_y + chat_h) - (cy + subbar_h + 10))};
            t->stroke(big_r, black, 3, 12);
            const char *btitle = active_turn->title[0] ? active_turn->title : ((active_turn->flags & kFlagUrgent) ? "重要提醒" : "重點訊息");
            draw_text_centered(g_w / 2, big_r.y + 10, FONT_M20, btitle, Color::Black);
            t->fill(Rect{28, (int16_t)(big_r.y + 38), (int16_t)(g_w - 56), 2}, black);
        }

        /* Draw Agent reply in crisp 22px Noto Sans CJK TC (auto-fallback to Unifont for rare chars) */
        if (page_buf) {
            draw_wrapped(reply_x, reply_y, reply_w, FONT_M20, page_buf, max_lines, line_gap, false, Color::Black);
            free(page_buf);
        }
    }

    if (s_kbd_collapsed) {
        const int bar_y = g_h - collapsed_bar_h;
        t->fill(Rect{0, (int16_t)bar_y, (int16_t)g_w, (int16_t)collapsed_bar_h}, white);
        t->fill(Rect{0, (int16_t)bar_y, (int16_t)g_w, 1}, black);
        const int expand_w = g_w - 220;
        const int cx = 22, cy = bar_y + collapsed_bar_h / 2;
        for (int k = -4; k <= 4; ++k) {
            int yy = cy + abs(k) - 2;
            t->fill(Rect{(int16_t)(cx + k), (int16_t)yy, 2, 2}, black);
        }
        draw_text_centered(expand_w / 2 + 8, bar_y + (collapsed_bar_h - lh20) / 2, FONT_M20, "展開鍵盤", Color::Black);
        t->fill(Rect{(int16_t)expand_w, (int16_t)(bar_y + 10), 1, (int16_t)(collapsed_bar_h - 20)}, black);
        draw_text_centered(expand_w + 55, bar_y + (collapsed_bar_h - lh20) / 2, FONT_M20, "< 上頁", Color::Black);
        t->fill(Rect{(int16_t)(expand_w + 110), (int16_t)(bar_y + 10), 1, (int16_t)(collapsed_bar_h - 20)}, black);
        draw_text_centered(expand_w + 165, bar_y + (collapsed_bar_h - lh20) / 2, FONT_M20, "下頁 >", Color::Black);
        return;
    }

    /* 3. Frameless Horizontal-Line Quick Bar (4 large 24px prompts OR 24px associative words) */
    if (qbar_y >= hdr_h + 4 && s_bar_count > 0) {
        const size_t shown_bar = s_bar_is_assoc ? s_bar_count : (s_bar_count > 4 ? 4 : s_bar_count);
        t->fill(Rect{0, (int16_t)qbar_y, (int16_t)g_w, (int16_t)qbar_h}, light);
        t->fill(Rect{0, (int16_t)qbar_y, (int16_t)g_w, 1}, black);
        t->fill(Rect{0, (int16_t)(qbar_y + qbar_h - 1), (int16_t)g_w, 1}, black);
        const int tag_w = s_bar_is_assoc ? 54 : 0;
        if (s_bar_is_assoc) {
            draw_text_centered(26, qbar_y + (qbar_h - lh16) / 2, FONT_M16, "聯想", Color::Black);
            t->fill(Rect{52, (int16_t)(qbar_y + 10), 1, (int16_t)(qbar_h - 20)}, black);
        }
        const int avail_w = g_w - tag_w;
        for (size_t i = 0; i < shown_bar; ++i) {
            int ix = tag_w + ((int)i * avail_w) / (int)shown_bar;
            int nx = tag_w + (((int)i + 1) * avail_w) / (int)shown_bar;
            int iw = nx - ix;
            if (i > 0) {
                t->fill(Rect{(int16_t)ix, (int16_t)(qbar_y + 10), 1, (int16_t)(qbar_h - 20)}, black);
            }
            draw_text_centered(ix + iw / 2, qbar_y + (qbar_h - lh20) / 2,
                               FONT_M20, s_bar_items[i], Color::Black);
        }
    }

    /* 4. Frameless Active Text Input Area + Far-Right Independent [送出] Button */
    t->fill(Rect{0, (int16_t)(input_y + input_h - 2), (int16_t)g_w, 2}, black);
    const int send_w = landscape ? 72 : 78;
    const int send_x = g_w - send_w - 6;
    const int send_y = input_y + 4;
    const int send_h = input_h - 10;
    const bool has_send_txt = (s_kbd.text() && s_kbd.text()[0] != '\0');
    Rect send_btn{(int16_t)send_x, (int16_t)send_y, (int16_t)send_w, (int16_t)send_h};
    if (has_send_txt) {
        t->fill(send_btn, black);
    } else {
        t->stroke(send_btn, black, 2);
    }
    const Paint s_fg = has_send_txt ? white : black;
    const int scx = send_x + send_w / 2;
    const int scy = send_y + send_h / 2;
    /* Crisp vector Send Arrow / Paper-Plane icon */
    t->line(freeink::ui::Point{(int16_t)(scx - 10), (int16_t)(scy - 7)}, freeink::ui::Point{(int16_t)(scx + 11), (int16_t)scy}, 2, s_fg);
    t->line(freeink::ui::Point{(int16_t)(scx + 11), (int16_t)scy}, freeink::ui::Point{(int16_t)(scx - 10), (int16_t)(scy + 7)}, 2, s_fg);
    t->line(freeink::ui::Point{(int16_t)(scx - 10), (int16_t)(scy - 7)}, freeink::ui::Point{(int16_t)(scx - 5), (int16_t)scy}, 2, s_fg);
    t->line(freeink::ui::Point{(int16_t)(scx - 5), (int16_t)scy}, freeink::ui::Point{(int16_t)(scx - 10), (int16_t)(scy + 7)}, 2, s_fg);
    t->fill(Rect{(int16_t)(scx - 5), (int16_t)(scy - 1), 13, 2}, s_fg);

    char pre_zh[64] = {};
    size_t pre_pos = 0;
    if (s_kbd.preedit()) {
        for (const char *q = s_kbd.preedit(); *q && pre_pos + 5 < sizeof(pre_zh); ++q) {
            const char *zh = sticky_keyboard::daqianKeyToZhuyin(*q);
            if (zh && zh[0]) {
                size_t zl = strlen(zh);
                if (pre_pos + zl < sizeof(pre_zh) - 1) { memcpy(pre_zh + pre_pos, zh, zl); pre_pos += zl; }
            } else {
                pre_zh[pre_pos++] = *q;
            }
        }
        pre_zh[pre_pos] = '\0';
    }
    char composed[576] = {};
    snprintf(composed, sizeof(composed), "%s%s", s_kbd.text() ? s_kbd.text() : "", pre_zh);
    FreeInkUiAdapter ui{t};
    const int max_vis_w = send_x - 24;
    const char *vis_start = composed;
    while (*vis_start && ui.measureMixedWidth(vis_start, true) > max_vis_w) {
        do { ++vis_start; } while (((unsigned char)*vis_start & 0xC0u) == 0x80u);
    }
    const int text_y = input_y + (input_h - 28) / 2;
    ui.drawText(14, text_y, true, sticky_ui_theme::G3, vis_start);
    const int caret_x = 14 + ui.measureMixedWidth(vis_start, true) + 2;
    if (caret_x < send_x - 8) {
        t->fill(Rect{(int16_t)caret_x, (int16_t)(input_y + (input_h - lh20) / 2), 2, (int16_t)lh20}, black);
    }

    /* 5. Taurus Gboard-style Keyboard + Candidate Bar + Handwriting Pad (confirmOnly=true, with pressed key inversion) */
    if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        sticky_keyboard::drawGboardKeyboard(ui, s_kbd, false, nullptr, &s_hw, false, true, &s_pressed_rect);
        xSemaphoreGive(s_hw_mutex);
    } else {
        sticky_keyboard::drawGboardKeyboard(ui, s_kbd, false, nullptr, &s_hw, false, true, &s_pressed_rect);
    }
}

bool taurus_chat_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (!s_open) return false;
    ensure_init();
    s_last_activity_us = now_us;
    const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000LL);
    const auto &lm = s_kbd.layout();
    const auto g = sticky_keyboard::computeGboardGeom(lm);

    /* Handwriting stroke capture inside pad */
    if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting &&
        x >= g.kx && x <= g.kx + g.kw && y >= g.ky && y <= g.ky + g.gridH) {
        if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            static sticky_handwriting::RefreshThrottle s_hw_draw_throttle;
            bool need_draw = true;
            if (down && !is_move) {
                s_hw.beginStroke(x, y, now_ms);
                s_hw_draw_throttle.reset(now_ms);
            } else if (down && is_move) {
                const bool added = s_hw.addPoint(x, y, now_ms);
                need_draw = added && s_hw_draw_throttle.shouldRedraw(now_ms);
            } else if (!down) {
                s_hw.endStroke(now_ms);
                s_hw.markStroke();
            }
            xSemaphoreGive(s_hw_mutex);
            if (need_draw) request_draw();
        }
        return true;
    }

    /* Track horizontal/vertical swipe gesture inside the Reply Area for effortless scrolling/paging */
    static bool s_reply_swiping = false;
    static int16_t s_reply_sx = 0, s_reply_sy = 0;
    const int hdr_h_sw = (g_w > g_h) ? 48 : 58;
    const int input_h_sw = (g_w > g_h) ? 42 : 52;
    const int qbar_h_sw = (g_w > g_h) ? 34 : 44;
    const int reply_bot_sw = s_kbd_collapsed ? (g_h - 48) : (lm.candidateBarRect.y - input_h_sw - 2 - qbar_h_sw - 2);
    if (down && !is_move && y > hdr_h_sw + 36 && y < reply_bot_sw) {
        s_reply_swiping = true;
        s_reply_sx = x;
        s_reply_sy = y;
        return true;
    }
    if (!down && s_reply_swiping) {
        s_reply_swiping = false;
        int dx = (int)x - (int)s_reply_sx;
        int dy = (int)y - (int)s_reply_sy;
        if (s_reply_total_pages > 1) {
            if (dx <= -45 || dy <= -45) {
                if (s_reply_page + 1 < s_reply_total_pages) ++s_reply_page;
                note_partial_refresh(false);
                return true;
            } else if (dx >= 45 || dy >= 45) {
                if (s_reply_page > 0) --s_reply_page;
                note_partial_refresh(false);
                return true;
            } else {
                /* Gentle tap left/right half still turns pages */
                if (x < g_w / 2 && s_reply_page > 0) --s_reply_page;
                else if (x >= g_w / 2 && s_reply_page + 1 < s_reply_total_pages) ++s_reply_page;
                note_partial_refresh(false);
                return true;
            }
        }
        return true;
    }

    /* Candidate bar horizontal swipe (Android-style left/right candidate paging) */
    static bool s_cand_swiping = false;
    static int16_t s_cand_sx = 0;
    const int expW_cand = 56;
    if (!s_kbd_collapsed && s_kbd.candidateCount() > 0u &&
        y >= lm.candidateBarRect.y && y <= lm.candidateBarRect.y + lm.candidateBarRect.h) {
        if (down && !is_move && x < lm.candidateBarRect.x + lm.candidateBarRect.w - expW_cand) {
            s_cand_swiping = true;
            s_cand_sx = x;
            return true;
        }
        if (!down && s_cand_swiping) {
            s_cand_swiping = false;
            int dx = (int)x - (int)s_cand_sx;
            if (dx <= -35) {
                s_kbd.nextCandidatePage();
                note_partial_refresh(false);
                return true;
            } else if (dx >= 35) {
                s_kbd.prevCandidatePage();
                note_partial_refresh(false);
                return true;
            } else {
                sticky_keyboard::handleUnifiedTouch(s_kbd, s_active_group, s_cand_sx, y, g_w, g_h, &s_hw, true);
                note_partial_refresh(false);
                return true;
            }
        }
    }
    if (!down && s_cand_swiping) s_cand_swiping = false;

    /* Expanded candidate panel horizontal swipe */
    static bool s_exp_swiping = false;
    static int16_t s_exp_sx = 0;
    if (!s_kbd_collapsed && s_kbd.isCandExpanded() && y >= g.ky && y < g.navY) {
        if (down && !is_move) {
            s_exp_swiping = true;
            s_exp_sx = x;
            return true;
        }
        if (!down && s_exp_swiping) {
            s_exp_swiping = false;
            int dx = (int)x - (int)s_exp_sx;
            if (dx <= -45) {
                s_kbd.nextCandExpandPage();
                note_partial_refresh(false);
                return true;
            } else if (dx >= 45) {
                s_kbd.prevCandExpandPage();
                note_partial_refresh(false);
                return true;
            } else {
                sticky_keyboard::handleUnifiedTouch(s_kbd, s_active_group, s_exp_sx, y, g_w, g_h, &s_hw, true);
                note_partial_refresh(false);
                return true;
            }
        }
    }
    if (!down && s_exp_swiping) s_exp_swiping = false;

    /* Long-press Backspace fast-delete while held */
    if (down && is_move) {
        if (s_bs_down && (now_us - s_bs_down_us >= 450000LL) && (now_us - s_bs_repeat_us >= 160000LL)) {
            s_bs_repeat_us = now_us;
            if (s_kbd.preedit() && s_kbd.preedit()[0]) s_kbd.clearPreedit();
            else s_kbd.pressBackspace();
            note_partial_refresh(false);
        }
        return true;
    }

    /* Finger release: clear pressed-key inversion & backspace hold state */
    if (!down) {
        s_bs_down = false;
        if (s_pressed_rect.valid) {
            s_pressed_rect.valid = false;
            request_draw();
        }
        return true;
    }

    /* On-Press immediate trigger for snappy CrossPlay-grade keyboard feel */
    if (y > g_h - 6) y = (int16_t)(g_h - 6);

    const bool landscape = (g_w > g_h);
    const int hdr_h = landscape ? 48 : 58;
    const int input_h = landscape ? 42 : 52;
    const int qbar_h = landscape ? 34 : 44;
    const int input_y = lm.candidateBarRect.y - input_h - 2;
    const int qbar_y = input_y - qbar_h - 2;

    /* 1. Header bar buttons */
    if (y <= hdr_h) {
        if (hit_header_back(x, y, hdr_h)) {
            taurus_chat_close();
            return true;
        }
        if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting &&
            x >= g_w - 304 && x <= g_w - 230) {
            if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                const auto cur = s_hw.inputMode();
                const auto next = (cur == sticky_handwriting::InputMode::Auto)
                                      ? sticky_handwriting::InputMode::ForceChinese
                                  : (cur == sticky_handwriting::InputMode::ForceChinese)
                                      ? sticky_handwriting::InputMode::ForceAlnum
                                      : sticky_handwriting::InputMode::Auto;
                s_hw.setInputMode(next);
                xSemaphoreGive(s_hw_mutex);
            }
            sticky_buzzer_beep_async(15);
            note_partial_refresh(false);
            return true;
        }
        if (x >= g_w - 224 && x <= g_w - 150) {
            s_hist_mode = !s_hist_mode;
            s_hist_view_idx = 0;
            s_reply_page = 0;
            navigation_changed();
            note_partial_refresh(false);
            return true;
        }
        if (x >= g_w - 146 && x <= g_w - 76) {
            s_voice_active = !s_voice_active;
            muse_input_touch_talk(s_voice_active);
            note_partial_refresh(false);
            return true;
        }
        if (x >= g_w - 72) {
            const bool has_input = (s_kbd.text() && s_kbd.text()[0]) ||
                                   (s_kbd.preedit() && s_kbd.preedit()[0]);
            if (has_input) {
                s_kbd.setText("");
                if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                    s_hw.clear();
                    xSemaphoreGive(s_hw_mutex);
                }
                note_partial_refresh(false);
            } else {
                /* Input is already empty: start a clean local New Chat screen (keep Flash history intact) */
                s_last_sent[0] = '\0';
                if (char *lb = ensure_last_reply_buf()) lb[0] = '\0';
                s_hist_mode = false;
                s_reply_page = 0;
                s_paged_reply_sig[0] = '\0';
                if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                    s_hw.clear();
                    xSemaphoreGive(s_hw_mutex);
                }
                navigation_changed();
                note_partial_refresh(false);
            }
            return true;
        }
        return true;
    }

    /* Collapsed bottom bar touch: [展開鍵盤 | 上頁 | 下頁] */
    if (s_kbd_collapsed && y >= g_h - 48) {
        const int expand_w = g_w - 220;
        if (x < expand_w) {
            s_kbd_collapsed = false;
            load_keyboard_resources();
            navigation_changed();
            note_partial_refresh(false);
        } else if (x < expand_w + 110) {
            if (s_reply_page > 0) --s_reply_page;
            note_partial_refresh(false);
        } else {
            if (s_reply_page + 1 < s_reply_total_pages) ++s_reply_page;
            note_partial_refresh(false);
        }
        return true;
    }

    /* 2. Reply area: Manual Pagination (< / >) & History Turn Browse (較新 / 較舊) */
    const int reply_bot = s_kbd_collapsed ? (g_h - 48) : qbar_y;
    if (y > hdr_h && y < reply_bot) {
        if (y <= hdr_h + 36) {
            int rx = g_w - 8;
            if (s_reply_total_pages > 1) {
                if (x >= rx - 34 && x <= rx) {
                    if (s_reply_page + 1 < s_reply_total_pages) ++s_reply_page;
                    note_partial_refresh(false);
                    return true;
                }
                rx -= 36;
                char pg[32];
                snprintf(pg, sizeof(pg), "%d/%d", s_reply_page + 1, s_reply_total_pages);
                rx -= text_width(FONT_M16, pg) + 10;
                if (x >= rx - 34 && x <= rx) {
                    if (s_reply_page > 0) --s_reply_page;
                    note_partial_refresh(false);
                    return true;
                }
                rx -= 38;
            }
            if (s_hist_mode && s_hist_count > 1) {
                if (x >= rx - 40 && x <= rx) {
                    if (s_hist_view_idx + 1 < s_hist_count) { ++s_hist_view_idx; s_reply_page = 0; }
                    note_partial_refresh(false);
                    return true;
                }
                rx -= 42;
                if (x >= rx - 40 && x <= rx) {
                    if (s_hist_view_idx > 0) { --s_hist_view_idx; s_reply_page = 0; }
                    note_partial_refresh(false);
                    return true;
                }
                rx -= 42;
            }
            if (x < rx - 8 && (!s_kbd.text() || !s_kbd.text()[0])) {
                const char *copy_src = s_last_sent;
                if (s_hist_mode && s_hist_count > 0) {
                    const ChatTurn *turn = history_get_turn(s_hist_view_idx);
                    if (turn) copy_src = turn->user_text;
                }
                if (copy_src && copy_src[0] && copy_src[0] != '(') {
                    s_kbd.setText(copy_src);
                    if (s_kbd_collapsed) {
                        s_kbd_collapsed = false;
                        load_keyboard_resources();
                        navigation_changed();
                    }
                    note_partial_refresh(false);
                    return true;
                }
            }
        } else if (s_reply_total_pages > 1) {
            /* Tap left/right half of reply text to flip pages comfortably */
            if (x < g_w / 2 && s_reply_page > 0) --s_reply_page;
            else if (x >= g_w / 2 && s_reply_page + 1 < s_reply_total_pages) ++s_reply_page;
            note_partial_refresh(false);
            return true;
        }
        return true;
    }

    /* 3. Dynamic Quick Bar touch (One-Tap Quick Prompt or Associative Phrase Append) */
    if (qbar_y >= hdr_h + 4 && y >= qbar_y && y <= qbar_y + qbar_h && s_bar_count > 0) {
        const size_t shown_bar = s_bar_is_assoc ? s_bar_count : (s_bar_count > 4 ? 4 : s_bar_count);
        const int tag_w = s_bar_is_assoc ? 54 : 0;
        const int avail_w = g_w - tag_w;
        if (x >= tag_w && x < g_w && avail_w > 0 && shown_bar > 0) {
            int idx = (x - tag_w) * (int)shown_bar / avail_w;
            if (idx >= (int)shown_bar) idx = (int)shown_bar - 1;
            if (idx >= 0 && idx < (int)shown_bar) {
                if (s_bar_is_assoc) {
                    /* Append associative phrase on a full UTF-8 codepoint boundary */
                    char next_buf[544] = {};
                    size_t pos = 0;
                    const char *base = s_kbd.text() ? s_kbd.text() : "";
                    size_t base_len = strlen(base);
                    if (base_len > 511) {
                        base_len = 511;
                        while (base_len > 0 && (static_cast<unsigned char>(base[base_len]) & 0xC0u) == 0x80u) {
                            --base_len;
                        }
                    }
                    memcpy(next_buf, base, base_len);
                    pos = base_len;
                    const char *phrase = s_bar_items[idx];
                    size_t rem = (sizeof(next_buf) - 1) - pos;
                    size_t phr_len = strlen(phrase);
                    if (phr_len > rem) {
                        phr_len = rem;
                        while (phr_len > 0 && (static_cast<unsigned char>(phrase[phr_len]) & 0xC0u) == 0x80u) {
                            --phr_len;
                        }
                    }
                    if (phr_len > 0) {
                        memcpy(next_buf + pos, phrase, phr_len);
                        pos += phr_len;
                    }
                    next_buf[pos] = '\0';
                    s_kbd.setText(next_buf);
                    note_partial_refresh(false);
                } else if (s_bar_has_voice_edit && idx == 0 && s_last_heard[0]) {
                    /* Bring latest voice STT text into input box for keyboard editing */
                    s_kbd.setText(s_last_heard);
                    note_partial_refresh(false);
                } else {
                    /* One-tap Quick Prompt: send immediately to Muse */
                    size_t plen = strlen(s_bar_items[idx]);
                    bool is_prefix_prompt = (plen >= 3 && strcmp(s_bar_items[idx] + plen - 3, "：") == 0) ||
                                            (plen >= 1 && s_bar_items[idx][plen - 1] == ':');
                    if (is_prefix_prompt) {
                        s_kbd.appendSymbolUtf8(s_bar_items[idx]);
                        update_quick_bar();
                        note_partial_refresh(false);
                    } else {
                        send_prompt_to_muse(s_bar_items[idx]);
                        note_partial_refresh(false);
                    }
                }
            }
        }
        return true;
    }

    /* 3.5 Independent [送出] button on far right of input bar */
    const int send_w = landscape ? 72 : 78;
    const int send_x = g_w - send_w - 6;
    if (y >= input_y && y < input_y + input_h) {
        if (x >= send_x) {
            const char *txt = s_kbd.text();
            if (txt && txt[0]) {
                send_prompt_to_muse(txt);
                s_kbd.setText("");
                if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                    s_hw.clear();
                    xSemaphoreGive(s_hw_mutex);
                }
                note_partial_refresh(false);
            }
        }
        return true;
    }

    /* 4. Unified Taurus Gboard touch dispatch + key-press inversion + Backspace hold tracking */
    {
        int rx = 0, ry = 0, rw = 0, rh = 0;
        if (sticky_keyboard::hitTestKeyRect(s_kbd, x, y, rx, ry, rw, rh)) {
            s_pressed_rect = {(int16_t)rx, (int16_t)ry, (int16_t)rw, (int16_t)rh, true};
        } else {
            s_pressed_rect.valid = false;
        }
        if (y >= g.actY && y < g.navY && x >= g.actX[4] && x < g.actX[4] + g.actW[4]) {
            s_bs_down = true;
            s_bs_down_us = now_us;
            s_bs_repeat_us = now_us;
        }
    }

    const auto prev_layer = s_kbd.layer();
    const uint8_t prev_sym = s_kbd.symPage();
    const bool prev_exp = s_kbd.isCandExpanded();
    int rc = 0;
    if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        rc = sticky_keyboard::handleUnifiedTouch(s_kbd, s_active_group, x, y, g_w, g_h, &s_hw, true);
        xSemaphoreGive(s_hw_mutex);
    }

    const bool major_switch = (s_kbd.layer() != prev_layer);
    if (major_switch || s_kbd.symPage() != prev_sym || s_kbd.isCandExpanded() != prev_exp) {
        navigation_changed();
    }

    if (rc == -1) {
        s_kbd_collapsed = true;
        s_pressed_rect.valid = false;
        s_bs_down = false;
        unload_keyboard_resources();
        navigation_changed();
        note_partial_refresh(false);
        return true;
    }

    note_partial_refresh(major_switch);
    return true;
}

bool taurus_chat_tick(void)
{
    if (!s_open) return false;
    const int64_t now_us = esp_timer_get_time();

    if (s_push_expire_us > 0 && now_us >= s_push_expire_us) {
        ESP_LOGI(TAG, "Push card duration expired -> closing reader (history kept)");
        taurus_chat_close();
        return true;
    }
    /* Auto-return to low-power standby face after inactivity (skipped if push card with duration_s=0) */
    const int64_t idle_limit = s_kbd_collapsed ? kIdleReadCloseUs : kIdleCloseUs;
    if (!s_push_card_active && !s_voice_active && !s_last_thinking && !s_hw_busy && s_last_activity_us > 0 &&
        (now_us - s_last_activity_us) >= idle_limit) {
        ESP_LOGI(TAG, "Chat idle -> returning to standby face");
        taurus_chat_close();
        return true;
    }

    bool redraw = s_hw_dirty.exchange(false);
    if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting &&
        s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000LL);
        if (s_hw.isIdleUnrecognized(now_ms, 650u)) {
            s_hw.markRecognized();
            const auto route = s_hw.decideRoute();
            if (route == sticky_handwriting::RouteDecision::OfflineAlnum) {
                s_hw.recognizeOffline();
                s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
                redraw = true;
            } else if (route == sticky_handwriting::RouteDecision::CloudChinese) {
                const auto g = sticky_keyboard::computeGboardGeom(s_kbd.layout());
                start_cloud_handwriting(g.kw, g.gridH);
                redraw = true;
            }
        }
        xSemaphoreGive(s_hw_mutex);
    }
    return redraw;
}


static void on_ext_chat_msg(bool is_user, const char *msg_id, const char *text)
{
    (void)msg_id;
    if (!text || !text[0]) return;
    if (!s_hist) {
        s_hist = (ChatTurn *)heap_caps_calloc(kMaxHistoryTurns, sizeof(ChatTurn), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_hist) s_hist = (ChatTurn *)calloc(kMaxHistoryTurns, sizeof(ChatTurn));
        if (s_hist) history_load_disk();
    }
    if (!s_hist) return;

    char clean[2048];
    strlcpy(clean, text, sizeof(clean));
    if (char *att = strstr(clean, "\n[file:")) *att = '\0';
    if (!clean[0] || strcmp(clean, "[Voice note]") == 0) return;

    if (is_user) {
        if (s_last_sent[0] && strncmp(s_last_sent, clean, 64) == 0) return;
        if (s_hist_count > 0) {
            int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
            if (strncmp(s_hist[latest].user_text, clean, 64) == 0) return;
        }
        char label[256];
        snprintf(label, sizeof(label), "[網頁/手機] %.230s", clean);
        history_push_user(label);
    } else {
        if (s_last_captured_reply && strncmp(s_last_captured_reply, clean, 96) == 0) return;
        if (s_hist_count > 0) {
            int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
            if (strncmp(s_hist[latest].reply_text, clean, 96) == 0) return;
            if (!s_hist[latest].reply_text[0]) {
                history_update_latest_reply(clean);
            } else {
                history_update_latest_reply(clean, "[Muse 推播]");
            }
        } else {
            history_update_latest_reply(clean, "[Muse 推播]");
        }
    }
    if (!s_open) {
        s_unread_ext_count.fetch_add(1);
    }
    request_draw();
}

void taurus_chat_init_ext_sync(void)
{
    static bool s_hooked = false;
    if (!s_hooked) {
        s_hooked = true;
        muse_hatch_set_ext_msg_cb(on_ext_chat_msg);
    }
}

int taurus_chat_unread_count(void)
{
    return s_unread_ext_count.load();
}

void taurus_chat_clear_unread(void)
{
    s_unread_ext_count.store(0);
}

}  // namespace muse_eink

extern "C" void muse_eink_taurus_capture_heard(const char *heard_text)
{
    if (!heard_text || !heard_text[0]) return;
    if (muse_eink::is_transient_caption(heard_text)) return;
    snprintf(muse_eink::s_last_heard, sizeof(muse_eink::s_last_heard), "%.255s", heard_text);
    if (muse_eink::s_open) muse_eink::request_draw();
}

extern "C" void muse_eink_taurus_notify_voice_stopped(void)
{
    if (muse_eink::s_voice_active) {
        muse_eink::s_voice_active = false;
        muse_eink::request_draw();
    }
}

extern "C" void muse_eink_taurus_capture_reply(const char *reply)
{
    if (!reply || !reply[0] || muse_eink::is_transient_caption(reply)) return;
    bool changed = false;
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    char *pb = muse_eink::ensure_pending_reply_buf();
    if (pb && strcmp(pb, reply) != 0) {
        strlcpy(pb, reply, muse_eink::kReplyBufSz);
        muse_eink::s_pending_user_label[0] = '\0';
        muse_eink::s_pending_auto_open = false;
        muse_eink::s_pending_reply_dirty = true;
        changed = true;
    }
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    if (changed) muse_eink::request_draw();
}

extern "C" void muse_eink_taurus_capture_proactive(const char *reply)
{
    if (!reply || !reply[0] || muse_eink::is_transient_caption(reply)) return;
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    char *pb = muse_eink::ensure_pending_reply_buf();
    if (pb) {
        strlcpy(pb, reply, muse_eink::kReplyBufSz);
        strlcpy(muse_eink::s_pending_user_label, "(主動推播 / 排程)", sizeof(muse_eink::s_pending_user_label));
        muse_eink::s_pending_auto_open = true;
        muse_eink::s_pending_reply_dirty = true;
    }
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    muse_eink::request_draw();
}

extern "C" bool muse_eink_taurus_flush_pending(void)
{
    char *pending = static_cast<char *>(heap_caps_malloc(muse_eink::kReplyBufSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pending) pending = static_cast<char *>(malloc(muse_eink::kReplyBufSz));
    char ulabel[64] = {};
    bool has_pending = false;
    bool auto_open = false;
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    if (pending && muse_eink::s_pending_reply_dirty && muse_eink::s_pending_reply && muse_eink::s_pending_reply[0]) {
        strlcpy(pending, muse_eink::s_pending_reply, muse_eink::kReplyBufSz);
        strlcpy(ulabel, muse_eink::s_pending_user_label, sizeof(ulabel));
        auto_open = muse_eink::s_pending_auto_open;
        muse_eink::s_pending_user_label[0] = '\0';
        muse_eink::s_pending_auto_open = false;
        muse_eink::s_pending_reply_dirty = false;
        has_pending = true;
    }
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    if (has_pending) {
        muse_eink::ensure_init();
        muse_eink::history_update_latest_reply(pending, ulabel[0] ? ulabel : nullptr);
    }
    free(pending);
    return auto_open;
}

extern "C" void muse_eink_taurus_clear_all_history(void)
{
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    if (muse_eink::s_pending_reply) muse_eink::s_pending_reply[0] = '\0';
    muse_eink::s_pending_reply_dirty = false;
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);

    if (muse_eink::s_hist) {
        memset(muse_eink::s_hist, 0, sizeof(muse_eink::ChatTurn) * muse_eink::kMaxHistoryTurns);
    }
    muse_eink::s_hist_count = 0;
    muse_eink::s_hist_head = 0;
    muse_eink::s_hist_mode = false;
    muse_eink::s_hist_view_idx = 0;
    muse_eink::s_last_sent[0] = '\0';
    if (muse_eink::s_last_captured_reply) muse_eink::s_last_captured_reply[0] = '\0';
    muse_eink::s_reply_page = 0;
    muse_eink::s_paged_reply_sig[0] = '\0';

#ifdef ESP_PLATFORM
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "chat_hist");
    if (part && part->size >= 4096u) {
        esp_partition_erase_range(part, 0, 4096u);
    }
#endif
    ESP_LOGI(muse_eink::TAG, "Cleared all chat history from PSRAM and flash");
}

namespace muse_eink {

bool taurus_chat_has_active_push(void)
{
    return s_open && s_push_card_active;
}

bool taurus_chat_handle_key(bool is_up)
{
    if (!s_open) return false;
    s_last_activity_us = esp_timer_get_time();
    if (is_up) {
        if (s_reply_page > 0) {
            --s_reply_page;
        } else if (s_hist_mode && s_hist_view_idx > 0) {
            --s_hist_view_idx;
            s_reply_page = 0;
        } else if (!s_hist_mode && s_hist_count > 0) {
            s_hist_mode = true;
            s_hist_view_idx = 0;
            s_reply_page = 0;
        } else {
            return false;
        }
    } else {
        if (s_reply_page + 1 < s_reply_total_pages) {
            ++s_reply_page;
        } else if (s_hist_count > 1) {
            if (!s_hist_mode) {
                s_hist_mode = true;
                s_hist_view_idx = 1;
            } else if (s_hist_view_idx + 1 < s_hist_count) {
                ++s_hist_view_idx;
            } else {
                return false;
            }
            s_reply_page = 0;
        } else {
            return false;
        }
    }
    note_partial_refresh(false);
    return true;
}

}  // namespace muse_eink

static const char *source_to_str(uint8_t src)
{
    if (src == muse_eink::kSrcPushText) return "push_text";
    if (src == muse_eink::kSrcPushImage) return "push_image";
    return "chat";
}

extern "C" int muse_eink_push_unread_count(void)
{
    int cnt = muse_eink::s_unread_ext_count.load();
    muse_eink::hist_lock();
    if (muse_eink::s_hist && muse_eink::s_hist_count > 0) {
        int u = 0;
        for (int i = 0; i < muse_eink::s_hist_count; ++i) {
            int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            if (muse_eink::s_hist[idx].flags & muse_eink::kFlagUnread) ++u;
        }
        if (u > cnt) cnt = u;
    }
    muse_eink::hist_unlock();
    return cnt;
}

extern "C" void muse_eink_push_text(const muse_push_text_req_t *req, muse_push_text_resp_t *resp)
{
    if (!resp) return;
    memset(resp, 0, sizeof(*resp));
    if (!req || !req->body || !req->body[0]) {
        resp->err_code = "missing_param";
        resp->err_msg = "body is required";
        return;
    }
    size_t blen = strlen(req->body);
    if (blen > 2048) {
        resp->err_code = "invalid_params";
        resp->err_msg = "body exceeds 2048 bytes UTF-8 limit";
        return;
    }

    char *clean_body = static_cast<char *>(heap_caps_calloc(1, 2064, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!clean_body) clean_body = static_cast<char *>(calloc(1, 2064));
    char *page_tmp = static_cast<char *>(heap_caps_calloc(1, 2064, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!page_tmp) page_tmp = static_cast<char *>(calloc(1, 2064));
    if (!clean_body || !page_tmp) {
        if (clean_body) heap_caps_free(clean_body);
        if (page_tmp) heap_caps_free(page_tmp);
        resp->err_code = "out_of_memory";
        resp->err_msg = "PSRAM allocation failed";
        return;
    }
    char clean_title[96] = "";
    char clean_id[40] = "";
    sticky_sanitize_utf8(req->body, clean_body, 2064);
    if (req->title && req->title[0]) sticky_sanitize_utf8(req->title, clean_title, sizeof(clean_title));
    if (req->push_id && req->push_id[0]) sticky_sanitize_utf8(req->push_id, clean_id, sizeof(clean_id));

    if (!clean_body[0]) {
        heap_caps_free(clean_body);
        heap_caps_free(page_tmp);
        resp->err_code = "invalid_params";
        resp->err_msg = "body empty after UTF-8 sanitize";
        return;
    }

    const int width_px = (req->layout == 2) ? (480 - 56) : (req->layout == 1 ? (480 - 40) : (480 - 24));
    const int max_lines = (req->layout == 2) ? 16 : (req->layout == 1 ? 20 : 22);
    int pages = muse_eink::paginate_reply(clean_body, muse_eink::FONT_M20, width_px, max_lines, 0, page_tmp, 2064);
    heap_caps_free(page_tmp);

    muse_eink::ensure_init();
    muse_eink::hist_lock();
    if (!muse_eink::s_hist) {
        muse_eink::hist_unlock();
        heap_caps_free(clean_body);
        resp->err_code = "unavailable";
        resp->err_msg = "history buffer not ready";
        return;
    }

    if (clean_id[0]) {
        for (int i = 0; i < muse_eink::s_hist_count; ++i) {
            int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            if (muse_eink::s_hist[idx].push_id[0] && strcmp(muse_eink::s_hist[idx].push_id, clean_id) == 0) {
                muse_eink::hist_unlock();
                heap_caps_free(clean_body);
                resp->ok = true;
                resp->pages = pages;
                resp->shown = false;
                resp->deduped = true;
                return;
            }
        }
    }

    int slot = muse_eink::s_hist_head;
    muse_eink::s_hist_head = (muse_eink::s_hist_head + 1) % muse_eink::kMaxHistoryTurns;
    if (muse_eink::s_hist_count < muse_eink::kMaxHistoryTurns) ++muse_eink::s_hist_count;

    muse_eink::ChatTurn &turn = muse_eink::s_hist[slot];
    memset(&turn, 0, sizeof(turn));
    turn.source = muse_eink::kSrcPushText;
    turn.flags = muse_eink::kFlagUnread | (req->urgent ? muse_eink::kFlagUrgent : 0);
    turn.layout = req->layout <= 2 ? req->layout : 0;
    turn.seq_id = muse_eink::s_hist_next_seq++;
    time_t dev_now = time(NULL);
    if (dev_now > 1700000000LL) {
        turn.ts = (int64_t)dev_now;
    } else if (req->ts > 1700000000LL) {
        turn.ts = req->ts;
        turn.flags |= muse_eink::kFlagTsFromPush;
    } else {
        turn.ts = 0;
    }
    strlcpy(turn.push_id, clean_id, sizeof(turn.push_id));
    strlcpy(turn.title, clean_title, sizeof(turn.title));
    strlcpy(turn.user_text, clean_title[0] ? clean_title : "(文字推播)", sizeof(turn.user_text));
    strlcpy(turn.reply_text, clean_body, sizeof(turn.reply_text));

    if (char *lb = muse_eink::ensure_last_reply_buf()) {
        strlcpy(lb, clean_body, muse_eink::kReplyBufSz);
    }
    strlcpy(muse_eink::s_last_sent, turn.user_text, sizeof(muse_eink::s_last_sent));
    muse_eink::history_save_disk();
    muse_eink::hist_unlock();

    sticky_dnd_cfg_t dnd{};
    sticky_dnd_get(&dnd);
    bool dnd_blocked = sticky_dnd_is_active() && !(req->urgent && dnd.urgent_bypass);
    float mode_t = 0;
    bool recording = (muse_state_mode(&mode_t) == MUSE_MODE_LISTENING);

    bool shown = false;
    if (!dnd_blocked && !recording) {
        muse_eink::s_push_card_active = true;
        muse_eink::s_push_expire_us = (req->duration_s > 0)
            ? (esp_timer_get_time() + (int64_t)req->duration_s * 1000000LL)
            : 0;
        muse_eink::s_hist_mode = false;
        muse_eink::s_hist_view_idx = 0;
        muse_eink::s_reply_page = 0;
        muse_eink::s_push_open_requested.store(true);
        muse_state_set_asleep(false);
        muse_state_poke();
        muse_eink::request_draw();
        if (req->urgent) {
            sticky_buzzer_beep_async(140);
        }
        shown = true;
    } else {
        muse_eink::s_unread_ext_count.fetch_add(1);
    }

    heap_caps_free(clean_body);
    resp->ok = true;
    resp->pages = pages;
    resp->shown = shown;
    resp->deduped = false;
}

extern "C" void muse_eink_record_push_image(const char *image_path, int64_t ts)
{
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    if (!muse_eink::s_hist) {
        muse_eink::hist_unlock();
        return;
    }
    int slot = muse_eink::s_hist_head;
    muse_eink::s_hist_head = (muse_eink::s_hist_head + 1) % muse_eink::kMaxHistoryTurns;
    if (muse_eink::s_hist_count < muse_eink::kMaxHistoryTurns) ++muse_eink::s_hist_count;

    muse_eink::ChatTurn &turn = muse_eink::s_hist[slot];
    memset(&turn, 0, sizeof(turn));
    turn.source = muse_eink::kSrcPushImage;
    turn.flags = muse_eink::kFlagUnread;
    turn.seq_id = muse_eink::s_hist_next_seq++;
    turn.ts = ts > 1700000000LL ? ts : (int64_t)time(NULL);
    strlcpy(turn.title, "推播圖片", sizeof(turn.title));
    if (image_path && image_path[0]) strlcpy(turn.image_path, image_path, sizeof(turn.image_path));
    strlcpy(turn.user_text, "推播圖片", sizeof(turn.user_text));
    snprintf(turn.reply_text, sizeof(turn.reply_text), "已收到推播圖片並快取至 %s",
             (image_path && image_path[0]) ? image_path : "(僅顯示)");
    muse_eink::history_save_disk();
    muse_eink::hist_unlock();
}

extern "C" bool muse_eink_taurus_consume_push_open(void)
{
    return muse_eink::s_push_open_requested.exchange(false);
}

extern "C" cJSON *muse_eink_history_list_json(int limit, int offset, const char *source_filter)
{
    if (limit <= 0 || limit > 32) limit = 16;
    if (offset < 0) offset = 0;

    muse_eink::ensure_init();
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return nullptr;

    muse_eink::hist_lock();
    int matched = 0;
    int added = 0;
    for (int i = 0; i < muse_eink::s_hist_count && added < limit; ++i) {
        int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
        const char *sstr = source_to_str(t.source);
        if (source_filter && source_filter[0]) {
            if (strcmp(source_filter, "push") == 0) {
                if (t.source == muse_eink::kSrcChat) continue;
            } else if (strcmp(source_filter, sstr) != 0) {
                continue;
            }
        }
        if (matched++ < offset) continue;
        cJSON *item = cJSON_CreateObject();
        char id_buf[48];
        if (t.push_id[0]) strlcpy(id_buf, t.push_id, sizeof(id_buf));
        else snprintf(id_buf, sizeof(id_buf), "%u", (unsigned)t.seq_id);
        cJSON_AddStringToObject(item, "id", id_buf);
        cJSON_AddNumberToObject(item, "ts", (double)t.ts);
        cJSON_AddStringToObject(item, "source", sstr);
        cJSON_AddStringToObject(item, "title", t.title[0] ? t.title : t.user_text);
        cJSON_AddBoolToObject(item, "unread", (t.flags & muse_eink::kFlagUnread) != 0);
        cJSON_AddStringToObject(item, "priority", (t.flags & muse_eink::kFlagUrgent) ? "urgent" : "normal");
        cJSON_AddItemToArray(arr, item);
        ++added;
    }
    muse_eink::hist_unlock();
    return arr;
}

extern "C" cJSON *muse_eink_history_read_json(const char *id_str)
{
    if (!id_str || !id_str[0]) return nullptr;
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    cJSON *obj = nullptr;
    for (int i = 0; i < muse_eink::s_hist_count; ++i) {
        int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
        char seq_buf[16];
        snprintf(seq_buf, sizeof(seq_buf), "%u", (unsigned)t.seq_id);
        if ((t.push_id[0] && strcmp(t.push_id, id_str) == 0) || strcmp(seq_buf, id_str) == 0) {
            obj = cJSON_CreateObject();
            cJSON_AddStringToObject(obj, "id", t.push_id[0] ? t.push_id : seq_buf);
            cJSON_AddNumberToObject(obj, "ts", (double)t.ts);
            cJSON_AddStringToObject(obj, "source", source_to_str(t.source));
            cJSON_AddStringToObject(obj, "title", t.title[0] ? t.title : t.user_text);
            cJSON_AddStringToObject(obj, "body", t.reply_text);
            cJSON_AddBoolToObject(obj, "unread", (t.flags & muse_eink::kFlagUnread) != 0);
            if (t.image_path[0]) cJSON_AddStringToObject(obj, "image_path", t.image_path);
            break;
        }
    }
    muse_eink::hist_unlock();
    return obj;
}

extern "C" void muse_eink_last_push_id(char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    for (int i = 0; i < muse_eink::s_hist_count; ++i) {
        int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
        if (t.source != muse_eink::kSrcChat) {
            if (t.push_id[0]) strlcpy(out, t.push_id, cap);
            else snprintf(out, cap, "%u", (unsigned)t.seq_id);
            break;
        }
    }
    muse_eink::hist_unlock();
}

extern "C" void muse_eink_push_card(const char *kind, cJSON *fields, const char *push_id,
                                    int64_t ts, muse_push_text_resp_t *resp)
{
    if (!resp) return;
    memset(resp, 0, sizeof(*resp));
    if (!kind || !kind[0] || !fields || !cJSON_IsObject(fields)) {
        resp->err_code = "invalid_params";
        resp->err_msg = "kind and fields object required";
        return;
    }
    const char *title_lbl = "Card";
    if (strcmp(kind, "weather") == 0) title_lbl = "Weather";
    else if (strcmp(kind, "calendar") == 0) title_lbl = "Calendar";
    else if (strcmp(kind, "reminder") == 0) title_lbl = "Reminder";
    else if (strcmp(kind, "countdown") == 0) title_lbl = "Countdown";
    else if (strcmp(kind, "message") == 0) title_lbl = "Message";

    char title_buf[64];
    cJSON *tf = cJSON_GetObjectItem(fields, "title");
    if (cJSON_IsString(tf) && tf->valuestring && tf->valuestring[0]) {
        strlcpy(title_buf, tf->valuestring, sizeof(title_buf));
    } else {
        strlcpy(title_buf, title_lbl, sizeof(title_buf));
    }

    char *body = (char *)malloc(2048);
    if (!body) {
        resp->err_code = "out_of_memory";
        resp->err_msg = "malloc failed";
        return;
    }
    body[0] = '\0';
    size_t pos = 0;
    for (cJSON *it = fields->child; it && pos < 1900; it = it->next) {
        if (!it->string || strcmp(it->string, "title") == 0) continue;
        char val[256] = "";
        if (cJSON_IsString(it) && it->valuestring) strlcpy(val, it->valuestring, sizeof(val));
        else if (cJSON_IsNumber(it)) snprintf(val, sizeof(val), "%.6g", it->valuedouble);
        else if (cJSON_IsBool(it)) strlcpy(val, cJSON_IsTrue(it) ? "true" : "false", sizeof(val));
        else continue;
        const size_t rem = 2048 - pos;
        int n = snprintf(body + pos, rem, "%s: %s\n", it->string, val);
        if (n > 0) pos += ((size_t)n >= rem) ? (rem - 1) : (size_t)n;
    }
    if (pos == 0) strlcpy(body, title_buf, 2048);

    muse_push_text_req_t req{};
    req.title = title_buf;
    req.body = body;
    req.duration_s = 0;
    req.layout = 1; /* card */
    req.urgent = (strcmp(kind, "reminder") == 0);
    req.push_id = push_id;
    req.ts = ts;
    muse_eink_push_text(&req, resp);
    free(body);
}

extern "C" int muse_eink_history_mark_read(const char *id_str)
{
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    int cnt = 0;
    for (int i = 0; i < muse_eink::s_hist_count; ++i) {
        int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
        if (!(t.flags & muse_eink::kFlagUnread)) continue;
        if (!id_str || !id_str[0]) {
            t.flags &= ~muse_eink::kFlagUnread;
            cnt++;
        } else {
            char seq_buf[16];
            snprintf(seq_buf, sizeof(seq_buf), "%u", (unsigned)t.seq_id);
            if ((t.push_id[0] && strcmp(t.push_id, id_str) == 0) || strcmp(seq_buf, id_str) == 0) {
                t.flags &= ~muse_eink::kFlagUnread;
                cnt++;
                break;
            }
        }
    }
    if (cnt > 0) muse_eink::history_save_disk();
    muse_eink::hist_unlock();
    return cnt;
}

extern "C" bool muse_eink_history_delete(const char *id_str)
{
    if (!id_str || !id_str[0]) return false;
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    int found_pos = -1;
    for (int i = 0; i < muse_eink::s_hist_count; ++i) {
        int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
        char seq_buf[16];
        snprintf(seq_buf, sizeof(seq_buf), "%u", (unsigned)t.seq_id);
        if ((t.push_id[0] && strcmp(t.push_id, id_str) == 0) || strcmp(seq_buf, id_str) == 0) {
            found_pos = i;
            if (t.image_path[0] && strncmp(t.image_path, "/storage/push_img/", 18) == 0) {
                unlink(t.image_path);
            }
            break;
        }
    }
    if (found_pos < 0) {
        muse_eink::hist_unlock();
        return false;
    }
    /* Shift older entries forward to fill the deleted slot */
    for (int j = found_pos; j < muse_eink::s_hist_count - 1; ++j) {
        int dst = (muse_eink::s_hist_head - 1 - j + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        int src = (muse_eink::s_hist_head - 2 - j + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        muse_eink::s_hist[dst] = muse_eink::s_hist[src];
    }
    muse_eink::s_hist_count--;
    muse_eink::history_save_disk();
    muse_eink::hist_unlock();
    return true;
}

extern "C" int muse_eink_history_clear(const char *source_filter)
{
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    if (!muse_eink::s_hist) {
        muse_eink::hist_unlock();
        return 0;
    }
    const size_t hist_bytes = sizeof(muse_eink::ChatTurn) * muse_eink::kMaxHistoryTurns;
    int removed = 0;
    if (!source_filter || !source_filter[0]) {
        removed = muse_eink::s_hist_count;
        muse_eink::s_hist_count = 0;
        muse_eink::s_hist_head = 0;
        memset(muse_eink::s_hist, 0, hist_bytes);
    } else {
        muse_eink::ChatTurn kept[muse_eink::kMaxHistoryTurns];
        int keep_n = 0;
        /* Iterate oldest to newest */
        for (int i = muse_eink::s_hist_count - 1; i >= 0; --i) {
            int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
            const char *sstr = source_to_str(t.source);
            bool match = (strcmp(source_filter, "push") == 0) ? (t.source != muse_eink::kSrcChat) : (strcmp(source_filter, sstr) == 0);
            if (match) {
                removed++;
            } else {
                kept[keep_n++] = t;
            }
        }
        memset(muse_eink::s_hist, 0, hist_bytes);
        for (int k = 0; k < keep_n; ++k) muse_eink::s_hist[k] = kept[k];
        muse_eink::s_hist_count = keep_n;
        muse_eink::s_hist_head = keep_n % muse_eink::kMaxHistoryTurns;
    }
    if (removed > 0) muse_eink::history_save_disk();
    muse_eink::hist_unlock();
    return removed;
}

extern "C" bool muse_eink_history_export(const char *format, char *out_path, size_t path_cap, size_t *out_bytes)
{
    bool is_md = (format && strcmp(format, "md") == 0);
    struct stat st{};
    const char *base = "/storage";
    if (stat("/sdcard", &st) == 0) {
        mkdir("/sdcard/muse", 0775);
        mkdir("/sdcard/muse/history", 0775);
        base = "/sdcard/muse/history";
    }
    char path[128];
    snprintf(path, sizeof(path), "%s/history_export.%s", base, is_md ? "md" : "json");
    FILE *fp = fopen(path, "w");
    if (!fp) return false;

    size_t total_bytes = 0;
    bool io_ok = true;
    if (is_md) {
        muse_eink::ensure_init();
        muse_eink::hist_lock();
        for (int i = 0; i < muse_eink::s_hist_count; ++i) {
            int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
            int n = fprintf(fp, "## [%s] %s (ts=%lld)\n\n%s\n\n",
                            source_to_str(t.source),
                            t.title[0] ? t.title : t.user_text,
                            (long long)t.ts, t.reply_text);
            if (n < 0) { io_ok = false; break; }
            total_bytes += (size_t)n;
        }
        muse_eink::hist_unlock();
    } else {
        cJSON *arr = muse_eink_history_list_json(32, 0, nullptr);
        char *txt = arr ? cJSON_PrintUnformatted(arr) : nullptr;
        if (arr) cJSON_Delete(arr);
        if (txt) {
            total_bytes = strlen(txt);
            if (fwrite(txt, 1, total_bytes, fp) != total_bytes) io_ok = false;
            free(txt);
        } else {
            io_ok = false;
        }
    }
    if (fclose(fp) != 0) io_ok = false;
    if (!io_ok) {
        remove(path);
        return false;
    }
    if (out_path && path_cap > 0) strlcpy(out_path, path, path_cap);
    if (out_bytes) *out_bytes = total_bytes;
    return true;
}

extern "C" void muse_eink_taurus_reload_quick_reply(void)
{
    muse_eink::load_nvs_quick_reply();
    muse_eink::update_quick_bar();
    if (muse_eink::taurus_chat_is_open()) {
        muse_eink::note_partial_refresh(false);
    }
}

extern "C" void muse_eink_taurus_reload_dict(void)
{
    if (!muse_eink::s_kbd_res_loaded) return;
    muse_eink::s_ctx_learner.clear();
    nvs_handle_t h = 0;
    if (nvs_open("taurus_ime", NVS_READONLY, &h) == ESP_OK) {
        char *buf = static_cast<char *>(heap_caps_calloc(1, 2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf) buf = static_cast<char *>(calloc(1, 2048));
        if (buf) {
            size_t len = 2048;
            if (nvs_get_str(h, "ctx_v1", buf, &len) == ESP_OK && buf[0]) {
                muse_eink::s_ctx_learner.importCsv(buf);
            }
            heap_caps_free(buf);
        }
        nvs_close(h);
    }
    muse_eink::update_quick_bar();
    if (muse_eink::taurus_chat_is_open()) {
        muse_eink::note_partial_refresh(false);
    }
}

extern "C" int muse_eink_history_import_json(cJSON *items_arr, int *out_skipped)
{
    if (out_skipped) *out_skipped = 0;
    if (!items_arr || !cJSON_IsArray(items_arr)) return 0;
    muse_eink::ensure_init();
    muse_eink::hist_lock();
    if (!muse_eink::s_hist) {
        muse_eink::hist_unlock();
        return 0;
    }
    int added = 0;
    int skipped = 0;
    int n = cJSON_GetArraySize(items_arr);
    for (int i = 0; i < n; ++i) {
        cJSON *it = cJSON_GetArrayItem(items_arr, i);
        if (!cJSON_IsObject(it)) continue;
        cJSON *ts_j = cJSON_GetObjectItem(it, "ts");
        int64_t ts = cJSON_IsNumber(ts_j) ? (int64_t)ts_j->valuedouble : 0;
        cJSON *title_j = cJSON_GetObjectItem(it, "title");
        cJSON *user_j = cJSON_GetObjectItem(it, "user");
        cJSON *reply_j = cJSON_GetObjectItem(it, "body");
        if (!cJSON_IsString(reply_j)) reply_j = cJSON_GetObjectItem(it, "reply");
        cJSON *src_j = cJSON_GetObjectItem(it, "source");
        cJSON *id_j = cJSON_GetObjectItem(it, "id");
        cJSON *img_j = cJSON_GetObjectItem(it, "image_path");
        cJSON *unr_j = cJSON_GetObjectItem(it, "unread");
        cJSON *prio_j = cJSON_GetObjectItem(it, "priority");
        const char *title = (cJSON_IsString(title_j) && title_j->valuestring) ? title_j->valuestring : "";
        const char *utxt = (cJSON_IsString(user_j) && user_j->valuestring) ? user_j->valuestring : title;
        const char *rtxt = (cJSON_IsString(reply_j) && reply_j->valuestring) ? reply_j->valuestring : "";
        const char *pid = (cJSON_IsString(id_j) && id_j->valuestring) ? id_j->valuestring : "";
        if (!utxt[0] && !rtxt[0] && !title[0]) continue;

        bool dup = false;
        for (int k = 0; k < muse_eink::s_hist_count; ++k) {
            const muse_eink::ChatTurn &ex = muse_eink::s_hist[k];
            if (ts > 0 && ex.ts == ts && strcmp(ex.title[0] ? ex.title : ex.user_text, title[0] ? title : utxt) == 0) {
                dup = true;
                break;
            }
            if (pid[0] && ex.push_id[0] && strcmp(ex.push_id, pid) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) { skipped++; continue; }

        int slot = muse_eink::s_hist_head;
        muse_eink::s_hist_head = (muse_eink::s_hist_head + 1) % muse_eink::kMaxHistoryTurns;
        if (muse_eink::s_hist_count < muse_eink::kMaxHistoryTurns) ++muse_eink::s_hist_count;
        muse_eink::ChatTurn &turn = muse_eink::s_hist[slot];
        memset(&turn, 0, sizeof(turn));
        const char *sstr = (cJSON_IsString(src_j) && src_j->valuestring) ? src_j->valuestring : "chat";
        turn.source = (strcmp(sstr, "push_text") == 0) ? muse_eink::kSrcPushText
                    : (strcmp(sstr, "push_image") == 0) ? muse_eink::kSrcPushImage
                                                        : muse_eink::kSrcChat;
        turn.seq_id = muse_eink::s_hist_next_seq++;
        turn.ts = ts > 1700000000LL ? ts : (int64_t)time(NULL);
        if (pid[0]) strlcpy(turn.push_id, pid, sizeof(turn.push_id));
        if (title[0]) strlcpy(turn.title, title, sizeof(turn.title));
        if (utxt[0]) strlcpy(turn.user_text, utxt, sizeof(turn.user_text));
        if (rtxt[0]) strlcpy(turn.reply_text, rtxt, sizeof(turn.reply_text));
        else if (title[0]) strlcpy(turn.reply_text, title, sizeof(turn.reply_text));
        if (cJSON_IsString(img_j) && img_j->valuestring && img_j->valuestring[0]) {
            strlcpy(turn.image_path, img_j->valuestring, sizeof(turn.image_path));
        }
        if (cJSON_IsTrue(unr_j)) turn.flags |= muse_eink::kFlagUnread;
        if (cJSON_IsString(prio_j) && prio_j->valuestring && strcmp(prio_j->valuestring, "urgent") == 0) {
            turn.flags |= muse_eink::kFlagUrgent;
        }
        added++;
    }
    if (added > 0) muse_eink::history_save_disk();
    muse_eink::hist_unlock();
    if (out_skipped) *out_skipped = skipped;
    return added;
}
