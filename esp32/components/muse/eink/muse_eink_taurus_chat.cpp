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
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "muse_http_util.h"
#include "muse_eink_md.h"
#include "muse_eink_util.h"
#include "muse_tch7_codec.h"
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
static constexpr int kMaxHistoryTurns = 96;
static constexpr int kLegacyV4V6Cap = 16;
static uint32_t s_tch7_gen = 0;
static int s_tch7_active_slot = -1;
static constexpr int64_t kIdleCloseUs = 120LL * 1000000LL;     /* 120s idle -> standby face */
static constexpr int64_t kIdleReadCloseUs = 180LL * 1000000LL; /* 180s idle in collapsed reading mode */
static constexpr int kCloudHwTimeoutMs = 2500;
static constexpr uint32_t kHistoryMagicV2 = 0x54434832u;   /* "TCH2" (1024B reply, 20 turns) */
static constexpr uint32_t kHistoryMagicV3 = 0x54434833u;   /* "TCH3" (2048B reply, 20 turns) */
static constexpr uint32_t kHistoryMagicV4 = 0x54434834u;   /* "TCH4" (6144B reply, 16 turns) */
static constexpr uint32_t kHistoryMagicV5 = 0x54434835u;   /* "TCH5" (v5 body-only CRC32) */
static constexpr uint32_t kHistoryMagic = 0x54434836u;     /* "TCH6" (v6 hdr+body CRC32, hdr-last commit) */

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
static std::atomic<bool> s_open_atomic{false};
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
static std::atomic<bool> s_reload_qr_req{false};
static std::atomic<bool> s_reload_dict_req{false};
static portMUX_TYPE s_hist_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void hist_lock(void) {
    SemaphoreHandle_t m = __atomic_load_n(&s_hist_mutex, __ATOMIC_ACQUIRE);
    if (!m) {
        SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
        portENTER_CRITICAL(&s_hist_init_mux);
        if (!s_hist_mutex) {
            __atomic_store_n(&s_hist_mutex, created, __ATOMIC_RELEASE);
            m = created;
            created = nullptr;
        } else {
            m = s_hist_mutex;
        }
        portEXIT_CRITICAL(&s_hist_init_mux);
        if (created) vSemaphoreDelete(created);
    }
    if (m) xSemaphoreTakeRecursive(m, portMAX_DELAY);
}
static void hist_unlock(void) {
    SemaphoreHandle_t m = __atomic_load_n(&s_hist_mutex, __ATOMIC_ACQUIRE);
    if (m) xSemaphoreGiveRecursive(m);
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
static uint8_t s_hist_filter = 0; /* 0=全部, 1=對話, 2=推播 */

static bool hist_turn_matches_filter(uint8_t src, uint8_t filter)
{
    if (filter == 0) return true;
    if (filter == 1) return (src == kSrcChat);
    return (src == kSrcPushText || src == kSrcPushImage);
}

static const char *hist_filter_label(uint8_t filter)
{
    if (filter == 1) return "對話";
    if (filter == 2) return "推播";
    return "全部";
}


static constexpr size_t kReplyBufSz = 6144;
static char *s_last_captured_reply = nullptr;
static portMUX_TYPE s_pending_mux = portMUX_INITIALIZER_UNLOCKED;
static char *get_pending_scratch(void)
{
    static char *s_pending_scratch = nullptr;
    if (!s_pending_scratch) {
        s_pending_scratch = static_cast<char *>(muse_eink_util::psram_malloc(kReplyBufSz));
        if (!s_pending_scratch) s_pending_scratch = static_cast<char *>(malloc(kReplyBufSz));
    }
    return s_pending_scratch;
}
static char *s_pending_reply = nullptr;
static char s_pending_user_label[64] = "";
static bool s_pending_auto_open = false;
static bool s_pending_reply_dirty = false;
static char s_pending_heard[256] = "";
static bool s_pending_heard_dirty = false;
static std::atomic<bool> s_voice_stop_req{false};
static bool s_push_ui_pending = false;
static uint32_t s_push_ui_dur_s = 0;
static char *s_push_body_buf = nullptr;
static char s_push_title_buf[128] = "";

static char *ensure_push_body_buf(void)
{
    if (!s_push_body_buf) {
        s_push_body_buf = (char *)muse_eink_util::psram_calloc(1, kReplyBufSz);
        if (!s_push_body_buf) s_push_body_buf = (char *)calloc(1, kReplyBufSz);
    }
    return s_push_body_buf;
}

struct ExtChatMsg {
    bool is_user;
    char text[1024];
};
static constexpr size_t kExtQCap = 8u;
static ExtChatMsg *s_ext_q = nullptr;
static size_t s_ext_q_head = 0;
static size_t s_ext_q_tail = 0;
static portMUX_TYPE s_ext_q_mux = portMUX_INITIALIZER_UNLOCKED;

static ExtChatMsg *ensure_ext_q_buf(void)
{
    ExtChatMsg *cur = __atomic_load_n(&s_ext_q, __ATOMIC_ACQUIRE);
    if (cur) return cur;
    ExtChatMsg *tmp = static_cast<ExtChatMsg *>(muse_eink_util::psram_calloc(kExtQCap, sizeof(ExtChatMsg)));
    if (!tmp) tmp = static_cast<ExtChatMsg *>(calloc(kExtQCap, sizeof(ExtChatMsg)));
    if (!tmp) return nullptr;
    portENTER_CRITICAL(&s_ext_q_mux);
    cur = s_ext_q;
    if (!cur) {
        __atomic_store_n(&s_ext_q, tmp, __ATOMIC_RELEASE);
        cur = tmp;
        tmp = nullptr;
    }
    portEXIT_CRITICAL(&s_ext_q_mux);
    if (tmp) heap_caps_free(tmp);
    return cur;
}
static std::atomic<int> s_unread_ext_count{0};

static char *ensure_last_reply_buf(void)
{
    if (!s_last_captured_reply) {
        s_last_captured_reply = (char *)muse_eink_util::psram_calloc(1, kReplyBufSz);
        if (!s_last_captured_reply) s_last_captured_reply = (char *)calloc(1, kReplyBufSz);
    }
    return s_last_captured_reply;
}

static char *ensure_pending_reply_buf(void)
{
    if (!s_pending_reply) {
        s_pending_reply = (char *)muse_eink_util::psram_calloc(1, kReplyBufSz);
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
                muse_eink_util::copy_utf8_safe(s_nvs_qr_items[s_nvs_qr_count++], sizeof(s_nvs_qr_items[0]), it->valuestring);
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

struct __attribute__((packed)) ChatSdIdxEntry {
    uint64_t offset;
    uint32_t len;
    uint32_t ts;
};
static_assert(sizeof(ChatSdIdxEntry) == 16, "ChatSdIdxEntry must be 16 bytes");

static constexpr const char *kSdChatHistDir = "/sdcard/muse/history";
static constexpr const char *kSdChatJsonl = "/sdcard/muse/history/chat.jsonl";
static constexpr const char *kSdChatIdx = "/sdcard/muse/history/chat.idx";

static std::atomic<uint32_t> s_sd_idx_count_cache{0};
static std::atomic<int64_t> s_sd_idx_cache_until_us{0};

static void sd_chat_idx_invalidate_cache(void)
{
    s_sd_idx_cache_until_us.store(0, std::memory_order_release);
}

static uint32_t sd_chat_idx_count(void)
{
#ifdef ESP_PLATFORM
    const int64_t now_us = esp_timer_get_time();
    if (now_us < s_sd_idx_cache_until_us.load(std::memory_order_acquire)) {
        return s_sd_idx_count_cache.load(std::memory_order_relaxed);
    }
#endif
    uint32_t cnt = 0;
    struct stat st{};
    if (stat(kSdChatIdx, &st) == 0 && st.st_size >= (off_t)sizeof(ChatSdIdxEntry)) {
        cnt = (uint32_t)(st.st_size / (off_t)sizeof(ChatSdIdxEntry));
    }
#ifdef ESP_PLATFORM
    s_sd_idx_count_cache.store(cnt, std::memory_order_relaxed);
    s_sd_idx_cache_until_us.store(now_us + 5000000LL, std::memory_order_release);
#endif
    return cnt;
}

static bool sd_chat_idx_append(const ChatTurn &turn)
{
    struct stat st{};
    if (stat("/sdcard", &st) != 0) return false;
    mkdir("/sdcard/muse", 0775);
    mkdir(kSdChatHistDir, 0775);

    cJSON *obj = cJSON_CreateObject();
    if (!obj) return false;
    cJSON_AddNumberToObject(obj, "ts", (double)turn.ts);
    cJSON_AddNumberToObject(obj, "flags", (double)turn.flags);
    cJSON_AddNumberToObject(obj, "src", (double)turn.source);
    cJSON_AddNumberToObject(obj, "lay", (double)turn.layout);
    cJSON_AddNumberToObject(obj, "seq", (double)turn.seq_id);
    cJSON_AddStringToObject(obj, "u", turn.user_text);
    cJSON_AddStringToObject(obj, "r", turn.reply_text);
    if (turn.push_id[0]) cJSON_AddStringToObject(obj, "p", turn.push_id);
    if (turn.title[0]) cJSON_AddStringToObject(obj, "t", turn.title);
    if (turn.image_path[0]) cJSON_AddStringToObject(obj, "img", turn.image_path);
    char *line = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!line) return false;
    const size_t line_len = strlen(line);
    if (line_len == 0 || line_len > 16384u) {
        free(line);
        return false;
    }

    FILE *jf = fopen(kSdChatJsonl, "ab");
    if (!jf) {
        free(line);
        return false;
    }
    if (fseeko(jf, 0, SEEK_END) != 0) {
        fclose(jf);
        free(line);
        return false;
    }
    const off_t off = ftello(jf);
    if (off < 0) {
        fclose(jf);
        free(line);
        return false;
    }
    bool j_ok = (fwrite(line, 1, line_len, jf) == line_len) && (fputc('\n', jf) != EOF) && (fflush(jf) == 0);
    if (j_ok) {
        int fd = fileno(jf);
        if (fd >= 0 && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) j_ok = false;
    }
    if (fclose(jf) != 0) j_ok = false;
    free(line);
    if (!j_ok) return false;

    ChatSdIdxEntry ent{};
    ent.offset = (uint64_t)off;
    ent.len = (uint32_t)(line_len + 1u);
    ent.ts = (uint32_t)(turn.ts > 0 ? turn.ts : 0);

    FILE *ixf = fopen(kSdChatIdx, "ab");
    if (!ixf) return false;
    bool i_ok = (fwrite(&ent, 1, sizeof(ent), ixf) == sizeof(ent)) && (fflush(ixf) == 0);
    if (i_ok) {
        int fd = fileno(ixf);
        if (fd >= 0 && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) i_ok = false;
    }
    if (fclose(ixf) != 0) i_ok = false;
    if (i_ok) sd_chat_idx_invalidate_cache();
    return i_ok;
}

static bool sd_chat_read_turn(uint32_t offset_from_newest, ChatTurn *out)
{
    if (!out) return false;
    const uint32_t total = sd_chat_idx_count();
    if (total == 0 || offset_from_newest >= total) return false;
    struct stat jst{};
    if (stat(kSdChatJsonl, &jst) != 0 || jst.st_size <= 0) return false;

    const uint32_t rec_idx = total - 1u - offset_from_newest;
    FILE *ixf = fopen(kSdChatIdx, "rb");
    if (!ixf) return false;
    ChatSdIdxEntry ent{};
    bool ok = (fseeko(ixf, (off_t)rec_idx * (off_t)sizeof(ent), SEEK_SET) == 0) &&
              (fread(&ent, 1, sizeof(ent), ixf) == sizeof(ent));
    fclose(ixf);
    if (!ok || ent.len == 0 || ent.len > 16385u) return false;
    if (ent.offset > (uint64_t)jst.st_size || (uint64_t)ent.len > (uint64_t)jst.st_size - ent.offset) {
        return false; /* Guard against truncated tail after sudden power loss */
    }

    char *buf = static_cast<char *>(muse_eink_util::psram_malloc(ent.len + 1u));
    if (!buf) buf = static_cast<char *>(malloc(ent.len + 1u));
    if (!buf) return false;

    FILE *jf = fopen(kSdChatJsonl, "rb");
    if (!jf) {
        free(buf);
        return false;
    }
    ok = (fseeko(jf, (off_t)ent.offset, SEEK_SET) == 0) && (fread(buf, 1, ent.len, jf) == ent.len);
    fclose(jf);
    if (!ok) {
        free(buf);
        return false;
    }
    buf[ent.len] = '\0';

    cJSON *obj = cJSON_Parse(buf);
    free(buf);
    if (!obj || !cJSON_IsObject(obj)) {
        cJSON_Delete(obj);
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (cJSON *v = cJSON_GetObjectItem(obj, "ts"); cJSON_IsNumber(v)) out->ts = (int64_t)v->valuedouble;
    if (cJSON *v = cJSON_GetObjectItem(obj, "flags"); cJSON_IsNumber(v)) out->flags = (uint8_t)v->valueint;
    if (cJSON *v = cJSON_GetObjectItem(obj, "src"); cJSON_IsNumber(v)) out->source = (uint8_t)v->valueint;
    if (cJSON *v = cJSON_GetObjectItem(obj, "lay"); cJSON_IsNumber(v)) out->layout = (uint8_t)v->valueint;
    if (cJSON *v = cJSON_GetObjectItem(obj, "seq"); cJSON_IsNumber(v)) out->seq_id = (uint32_t)v->valuedouble;
    if (cJSON *v = cJSON_GetObjectItem(obj, "u"); cJSON_IsString(v) && v->valuestring) strlcpy(out->user_text, v->valuestring, sizeof(out->user_text));
    if (cJSON *v = cJSON_GetObjectItem(obj, "r"); cJSON_IsString(v) && v->valuestring) strlcpy(out->reply_text, v->valuestring, sizeof(out->reply_text));
    if (cJSON *v = cJSON_GetObjectItem(obj, "p"); cJSON_IsString(v) && v->valuestring) strlcpy(out->push_id, v->valuestring, sizeof(out->push_id));
    if (cJSON *v = cJSON_GetObjectItem(obj, "t"); cJSON_IsString(v) && v->valuestring) strlcpy(out->title, v->valuestring, sizeof(out->title));
    if (cJSON *v = cJSON_GetObjectItem(obj, "img"); cJSON_IsString(v) && v->valuestring) strlcpy(out->image_path, v->valuestring, sizeof(out->image_path));
    /* Backwards compatibility: infer push source for legacy SD entries lacking 'src' */
    if (!cJSON_HasObjectItem(obj, "src") && out->push_id[0]) {
        out->source = out->image_path[0] ? kSrcPushImage : kSrcPushText;
    }
    cJSON_Delete(obj);
    return out->reply_text[0] != '\0';
}

static void sd_archive_turn(const ChatTurn &turn)
{
    if (!turn.reply_text[0]) return;
    uint64_t h = fnv1a_pair(turn.user_text, turn.reply_text);
    if (h == s_sd_last_hash) return;
    struct stat st{};
    if (stat("/sdcard", &st) != 0) return;
    sd_chat_idx_append(turn);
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

static uint32_t hist_full_crc32(const HistoryHeader &hdr, const ChatTurn *turns, size_t body_sz)
{
#ifdef ESP_PLATFORM
    struct {
        uint32_t magic;
        uint16_t count;
        uint16_t head;
        uint32_t next_seq;
    } meta{hdr.magic, hdr.count, hdr.head, hdr.next_seq};
    uint32_t c = hist_crc32(&meta, sizeof(meta));
    return esp_crc32_le(c, reinterpret_cast<const uint8_t *>(turns), body_sz);
#else
    (void)hdr; (void)turns; (void)body_sz; return 1u;
#endif
}

static void sanitize_loaded_turns(ChatTurn *turns, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        turns[i].push_id[sizeof(turns[i].push_id) - 1] = '\0';
        turns[i].title[sizeof(turns[i].title) - 1] = '\0';
        turns[i].image_path[sizeof(turns[i].image_path) - 1] = '\0';
        turns[i].user_text[sizeof(turns[i].user_text) - 1] = '\0';
        turns[i].reply_text[sizeof(turns[i].reply_text) - 1] = '\0';
    }
}

static constexpr int64_t kHistSaveDebounceUs = 2500000LL; /* 2.5 s debounce */
static std::atomic<bool> s_hist_dirty{false};
static std::atomic<int64_t> s_hist_dirty_since_us{0};

static void history_mark_dirty(void)
{
#ifdef ESP_PLATFORM
    if (!s_hist_dirty.exchange(true, std::memory_order_acq_rel)) {
        s_hist_dirty_since_us.store(esp_timer_get_time(), std::memory_order_release);
    }
#else
    s_hist_dirty.store(true, std::memory_order_release);
#endif
}

static void history_save_disk(void)
{
    if (!s_hist) return;
    const int safe_count = (s_hist_count < 0) ? 0 : (s_hist_count > kMaxHistoryTurns ? kMaxHistoryTurns : s_hist_count);
    const int safe_head = (s_hist_head < 0) ? 0 : (s_hist_head % kMaxHistoryTurns);
#ifdef ESP_PLATFORM
    bool saved = false;
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "chat_hist");
    if (!part || part->size < muse_tch7::kSlotSize) {
        s_hist_dirty_since_us.store(esp_timer_get_time(), std::memory_order_release);
        ESP_LOGW(TAG, "history_save_disk: chat_hist partition missing/too small; retaining dirty flag");
        return;
    }

    uint8_t *slot_buf = static_cast<uint8_t *>(muse_eink_util::psram_calloc(1, muse_tch7::kSlotSize));
    muse_tch7::TurnView *views = static_cast<muse_tch7::TurnView *>(
        muse_eink_util::psram_calloc(kMaxHistoryTurns, sizeof(muse_tch7::TurnView)));
    if (!slot_buf || !views) {
        if (slot_buf) heap_caps_free(slot_buf);
        if (views) heap_caps_free(views);
        s_hist_dirty_since_us.store(esp_timer_get_time(), std::memory_order_release);
        ESP_LOGW(TAG, "history_save_disk: PSRAM alloc failed; deferring retry");
        return;
    }

    for (int i = 0; i < safe_count; ++i) {
        const int idx = (safe_head - safe_count + i + kMaxHistoryTurns * 2) % kMaxHistoryTurns;
        const ChatTurn &ct = s_hist[idx];
        views[i].source = ct.source;
        views[i].flags = ct.flags;
        views[i].layout = ct.layout;
        views[i].seq_id = ct.seq_id;
        views[i].ts = ct.ts;
        views[i].push_id = ct.push_id;
        views[i].title = ct.title;
        views[i].image_path = ct.image_path;
        views[i].user_text = ct.user_text;
        views[i].reply_text = ct.reply_text;
    }

    const bool dual_slot = (part->size >= muse_tch7::kSlotSize * 2u);
    const int next_slot = dual_slot ? ((s_tch7_active_slot == 0) ? 1 : 0) : 0;
    uint32_t next_gen = s_tch7_gen + 1u;
    if (next_gen == 0u) next_gen = 1u;

    size_t kept = 0u;
    const size_t encoded = muse_tch7::encode_slot(slot_buf, muse_tch7::kSlotSize, views,
                                                  static_cast<size_t>(safe_count), next_gen,
                                                  s_hist_next_seq, &kept);
    if (encoded >= sizeof(muse_tch7::Tch7Header)) {
        const size_t slot_off = static_cast<size_t>(next_slot) * muse_tch7::kSlotSize;
        size_t erase_sz = ((encoded + 4095u) / 4096u) * 4096u;
        if (erase_sz > muse_tch7::kSlotSize) erase_sz = muse_tch7::kSlotSize;
        if (esp_partition_erase_range(part, slot_off, erase_sz) == ESP_OK) {
            bool ok = true;
            if (encoded > sizeof(muse_tch7::Tch7Header)) {
                ok = (esp_partition_write(part, slot_off + sizeof(muse_tch7::Tch7Header),
                                          slot_buf + sizeof(muse_tch7::Tch7Header),
                                          encoded - sizeof(muse_tch7::Tch7Header)) == ESP_OK);
            }
            /* Commit header LAST so brownout never leaves a half-written valid slot */
            if (ok && esp_partition_write(part, slot_off, slot_buf, sizeof(muse_tch7::Tch7Header)) == ESP_OK) {
                s_tch7_gen = next_gen;
                s_tch7_active_slot = next_slot;
                saved = true;
                ESP_LOGI(TAG, "Saved %u/%d turns (TCH7 slot %c gen=%u, %u B)",
                         (unsigned)kept, safe_count, next_slot ? 'B' : 'A',
                         (unsigned)next_gen, (unsigned)encoded);
            }
        }
    }
    heap_caps_free(views);
    heap_caps_free(slot_buf);
    if (saved) {
        s_hist_dirty.store(false, std::memory_order_release);
        s_hist_dirty_since_us.store(0, std::memory_order_release);
    } else {
        /* Back off by kHistSaveDebounceUs before retrying to avoid tight erase/write loops */
        s_hist_dirty_since_us.store(esp_timer_get_time(), std::memory_order_release);
        ESP_LOGW(TAG, "history_save_disk: TCH7 commit failed; retaining dirty flag for backoff retry");
    }
#else
    s_hist_dirty.store(false, std::memory_order_release);
    s_hist_dirty_since_us.store(0, std::memory_order_release);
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

    /* 1. Try TCH7 Dual-Slot Ping-Pong (Slot A @ 0x00000, Slot B @ 0x10000) */
    if (part->size >= muse_tch7::kSlotSize) {
        uint8_t *slot_buf = static_cast<uint8_t *>(muse_eink_util::psram_calloc(1, muse_tch7::kSlotSize));
        if (slot_buf) {
            const int num_slots = (part->size >= muse_tch7::kSlotSize * 2u) ? 2 : 1;
            int best_slot = -1;
            muse_tch7::Tch7Header best_hdr{};
            for (int s = 0; s < num_slots; ++s) {
                const size_t off = static_cast<size_t>(s) * muse_tch7::kSlotSize;
                muse_tch7::Tch7Header probe{};
                if (esp_partition_read(part, off, &probe, sizeof(probe)) != ESP_OK) continue;
                if (probe.magic != muse_tch7::kMagic || probe.version != muse_tch7::kVersion ||
                    probe.count > muse_tch7::kMaxTurns) {
                    continue;
                }
                const size_t need = sizeof(muse_tch7::Tch7Header) +
                                    static_cast<size_t>(probe.count) * sizeof(muse_tch7::Tch7Meta) +
                                    static_cast<size_t>(probe.pool_bytes);
                if (need > muse_tch7::kSlotSize) continue;
                if (esp_partition_read(part, off, slot_buf, need) != ESP_OK) continue;
                muse_tch7::Tch7Header valid_hdr{};
                if (muse_tch7::validate_slot(slot_buf, need, &valid_hdr)) {
                    if (best_slot < 0 || valid_hdr.generation > best_hdr.generation) {
                        best_slot = s;
                        best_hdr = valid_hdr;
                    }
                }
            }
            if (best_slot >= 0) {
                const size_t off = static_cast<size_t>(best_slot) * muse_tch7::kSlotSize;
                const size_t need = sizeof(muse_tch7::Tch7Header) +
                                    static_cast<size_t>(best_hdr.count) * sizeof(muse_tch7::Tch7Meta) +
                                    static_cast<size_t>(best_hdr.pool_bytes);
                if (esp_partition_read(part, off, slot_buf, need) == ESP_OK) {
                    memset(s_hist, 0, sizeof(ChatTurn) * kMaxHistoryTurns);
                    int idx = 0;
                    auto copy_slice = [](char *dst, size_t cap, const char *pool, uint16_t soff, uint16_t slen) {
                        if (!dst || cap == 0) return;
                        dst[0] = '\0';
                        if (slen == 0) return;
                        size_t n = slen;
                        if (n >= cap) n = cap - 1;
                        memcpy(dst, pool + soff, n);
                        dst[n] = '\0';
                    };
                    if (muse_tch7::decode_slot(slot_buf, need, [&](const muse_tch7::Tch7Meta &m, const char *pool) {
                        if (idx >= kMaxHistoryTurns) return;
                        ChatTurn &ct = s_hist[idx++];
                        ct.source = m.source;
                        ct.flags = m.flags;
                        ct.layout = m.layout;
                        ct.seq_id = m.seq_id;
                        ct.ts = m.ts;
                        copy_slice(ct.push_id, sizeof(ct.push_id), pool, m.push_id_off, m.push_id_len);
                        copy_slice(ct.title, sizeof(ct.title), pool, m.title_off, m.title_len);
                        copy_slice(ct.image_path, sizeof(ct.image_path), pool, m.img_off, m.img_len);
                        copy_slice(ct.user_text, sizeof(ct.user_text), pool, m.user_off, m.user_len);
                        copy_slice(ct.reply_text, sizeof(ct.reply_text), pool, m.reply_off, m.reply_len);
                    })) {
                        sanitize_loaded_turns(s_hist, kMaxHistoryTurns);
                        s_hist_count = idx;
                        s_hist_head = idx % kMaxHistoryTurns;
                        s_hist_next_seq = best_hdr.next_seq > 0 ? best_hdr.next_seq : (uint32_t)(idx + 1);
                        s_tch7_gen = best_hdr.generation;
                        s_tch7_active_slot = best_slot;
                        ESP_LOGI(TAG, "Restored %d turns (TCH7 slot %c gen=%u, pool=%u B) from 'chat_hist'",
                                 s_hist_count, best_slot ? 'B' : 'A',
                                 (unsigned)best_hdr.generation, (unsigned)best_hdr.pool_bytes);
                        heap_caps_free(slot_buf);
                        return;
                    }
                }
            }
            heap_caps_free(slot_buf);
        }
    }

    /* 2. Legacy TCH6 / TCH5 / TCH4 / TCH3 / TCH2 one-time migration -> TCH7 */
    HistoryHeader hdr{};
    if (esp_partition_read(part, 0, &hdr, sizeof(hdr)) == ESP_OK) {
        if ((hdr.magic == kHistoryMagic || (hdr.magic == kHistoryMagicV5 && hdr.crc32 != 0)) &&
            hdr.count <= kLegacyV4V6Cap && hdr.head < kLegacyV4V6Cap) {
            const size_t body_sz = sizeof(ChatTurn) * kLegacyV4V6Cap;
            ChatTurn *legacy = static_cast<ChatTurn *>(muse_eink_util::psram_calloc(kLegacyV4V6Cap, sizeof(ChatTurn)));
            if (legacy && esp_partition_read(part, sizeof(hdr), legacy, body_sz) == ESP_OK) {
                const uint32_t crc = (hdr.magic == kHistoryMagic)
                                         ? hist_full_crc32(hdr, legacy, body_sz)
                                         : hist_crc32(legacy, body_sz);
                if (crc == hdr.crc32) {
                    sanitize_loaded_turns(legacy, kLegacyV4V6Cap);
                    const int keep = hdr.count;
                    memset(s_hist, 0, sizeof(ChatTurn) * kMaxHistoryTurns);
                    for (int i = 0; i < keep; ++i) {
                        const int src = (hdr.head - keep + i + kLegacyV4V6Cap * 2) % kLegacyV4V6Cap;
                        s_hist[i] = legacy[src];
                    }
                    s_hist_count = keep;
                    s_hist_head = keep % kMaxHistoryTurns;
                    s_hist_next_seq = hdr.next_seq > 0 ? hdr.next_seq : (uint32_t)(keep + 1);
                    history_save_disk();
                    ESP_LOGI(TAG, "Migrated %d turns (%s->TCH7) from 'chat_hist'",
                             s_hist_count, hdr.magic == kHistoryMagic ? "v6" : "v5");
                } else {
                    ESP_LOGW(TAG, "chat_hist legacy CRC mismatch (got %08x want %08x); resetting",
                             (unsigned)crc, (unsigned)hdr.crc32);
                }
            }
            if (legacy) heap_caps_free(legacy);
        } else if (hdr.magic == kHistoryMagicV4 && hdr.count <= kLegacyV4V6Cap && hdr.head < kLegacyV4V6Cap) {
            ChatTurnV4 *v4 = static_cast<ChatTurnV4 *>(
                muse_eink_util::psram_calloc(kLegacyV4V6Cap, sizeof(ChatTurnV4)));
            if (v4 && esp_partition_read(part, sizeof(HistoryHeaderV4), v4, sizeof(ChatTurnV4) * kLegacyV4V6Cap) == ESP_OK) {
                const int keep = hdr.count;
                for (int i = 0; i < keep; ++i) {
                    int src = (hdr.head - keep + i + kLegacyV4V6Cap * 2) % kLegacyV4V6Cap;
                    v4[src].user_text[sizeof(v4[src].user_text) - 1] = '\0';
                    v4[src].reply_text[sizeof(v4[src].reply_text) - 1] = '\0';
                    memset(&s_hist[i], 0, sizeof(ChatTurn));
                    s_hist[i].source = kSrcChat;
                    s_hist[i].seq_id = s_hist_next_seq++;
                    muse_eink_util::copy_utf8_safe(s_hist[i].user_text, sizeof(s_hist[i].user_text), v4[src].user_text);
                    muse_eink_util::copy_utf8_safe(s_hist[i].reply_text, sizeof(s_hist[i].reply_text), v4[src].reply_text);
                }
                s_hist_count = keep;
                s_hist_head = keep % kMaxHistoryTurns;
                history_save_disk();
                ESP_LOGI(TAG, "Migrated %d chat turns (v4->TCH7) from flash", s_hist_count);
            }
            if (v4) heap_caps_free(v4);
        } else if ((hdr.magic == kHistoryMagicV3 || hdr.magic == kHistoryMagicV2) &&
                   hdr.count <= 20 && hdr.head < 20) {
            const int old_cap = 20;
            const int keep = hdr.count > kMaxHistoryTurns ? kMaxHistoryTurns : (int)hdr.count;
            if (hdr.magic == kHistoryMagicV3) {
                ChatTurnV3 *v3 = static_cast<ChatTurnV3 *>(
                    muse_eink_util::psram_calloc(old_cap, sizeof(ChatTurnV3)));
                if (v3 && esp_partition_read(part, sizeof(HistoryHeaderV4), v3, sizeof(ChatTurnV3) * old_cap) == ESP_OK) {
                    for (int i = 0; i < keep; ++i) {
                        int src = (hdr.head - keep + i + old_cap * 2) % old_cap;
                        v3[src].user_text[sizeof(v3[src].user_text) - 1] = '\0';
                        v3[src].reply_text[sizeof(v3[src].reply_text) - 1] = '\0';
                        memset(&s_hist[i], 0, sizeof(ChatTurn));
                        s_hist[i].source = kSrcChat;
                        s_hist[i].seq_id = s_hist_next_seq++;
                        muse_eink_util::copy_utf8_safe(s_hist[i].user_text, sizeof(s_hist[i].user_text), v3[src].user_text);
                        muse_eink_util::copy_utf8_safe(s_hist[i].reply_text, sizeof(s_hist[i].reply_text), v3[src].reply_text);
                    }
                    s_hist_count = keep;
                    s_hist_head = keep % kMaxHistoryTurns;
                    history_save_disk();
                    ESP_LOGI(TAG, "Migrated %d chat turns (v3->TCH7) from flash", s_hist_count);
                }
                if (v3) heap_caps_free(v3);
            } else {
                ChatTurnV2 *v2 = static_cast<ChatTurnV2 *>(
                    muse_eink_util::psram_calloc(old_cap, sizeof(ChatTurnV2)));
                if (v2 && esp_partition_read(part, sizeof(HistoryHeaderV4), v2, sizeof(ChatTurnV2) * old_cap) == ESP_OK) {
                    for (int i = 0; i < keep; ++i) {
                        int src = (hdr.head - keep + i + old_cap * 2) % old_cap;
                        v2[src].user_text[sizeof(v2[src].user_text) - 1] = '\0';
                        v2[src].reply_text[sizeof(v2[src].reply_text) - 1] = '\0';
                        memset(&s_hist[i], 0, sizeof(ChatTurn));
                        s_hist[i].source = kSrcChat;
                        s_hist[i].seq_id = s_hist_next_seq++;
                        muse_eink_util::copy_utf8_safe(s_hist[i].user_text, sizeof(s_hist[i].user_text), v2[src].user_text);
                        muse_eink_util::copy_utf8_safe(s_hist[i].reply_text, sizeof(s_hist[i].reply_text), v2[src].reply_text);
                    }
                    s_hist_count = keep;
                    s_hist_head = keep % kMaxHistoryTurns;
                    history_save_disk();
                    ESP_LOGI(TAG, "Migrated %d chat turns (v2->TCH7) from flash", s_hist_count);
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
    hist_lock();
    sd_archive_latest_if_ready();
    int slot = s_hist_head;
    s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
    if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
    memset(&s_hist[slot], 0, sizeof(ChatTurn));
    s_hist[slot].source = kSrcChat;
    s_hist[slot].seq_id = s_hist_next_seq++;
    s_hist[slot].ts = (int64_t)time(NULL);
    muse_eink_util::copy_utf8_safe(s_hist[slot].user_text, sizeof(s_hist[slot].user_text), user_msg);
    s_hist[slot].reply_text[0] = '\0';
    if (s_last_captured_reply) s_last_captured_reply[0] = '\0';
    s_hist_view_idx = 0;
    s_reply_page = 0;
    history_mark_dirty();
    hist_unlock();
}

static void history_update_latest_reply(const char *reply, const char *override_user_label = nullptr, bool is_push = false)
{
    if (!s_hist || is_transient_caption(reply)) return;
    char *lb = ensure_last_reply_buf();
    if (!lb) return;
    if (!override_user_label && strcmp(lb, reply) == 0) {
        bool latest_has_reply = false;
        hist_lock();
        if (s_hist_count > 0) {
            int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
            latest_has_reply = (s_hist[latest].reply_text[0] != '\0');
        }
        hist_unlock();
        if (latest_has_reply) return;
    }
    strlcpy(lb, reply, kReplyBufSz);
    s_last_activity_us = esp_timer_get_time();
    hist_lock();
    if (override_user_label && override_user_label[0]) {
        sd_archive_latest_if_ready();
        int slot = s_hist_head;
        s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
        if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
        memset(&s_hist[slot], 0, sizeof(ChatTurn));
        s_hist[slot].source = is_push ? kSrcPushText : kSrcChat;
        s_hist[slot].seq_id = s_hist_next_seq++;
        s_hist[slot].ts = (int64_t)time(NULL);
        strlcpy(s_hist[slot].user_text, override_user_label, sizeof(s_hist[slot].user_text));
        strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
        if (!is_push) {
            strlcpy(s_last_sent, override_user_label, sizeof(s_last_sent));
        }
        s_hist_mode = false;
        s_hist_view_idx = 0;
        s_reply_page = 0;
    } else if (s_hist_count == 0) {
        /* Voice turn or first reply without typed prompt */
        int slot = s_hist_head;
        s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
        s_hist_count = 1;
        memset(&s_hist[slot], 0, sizeof(ChatTurn));
        s_hist[slot].source = is_push ? kSrcPushText : kSrcChat;
        s_hist[slot].seq_id = s_hist_next_seq++;
        s_hist[slot].ts = (int64_t)time(NULL);
        strlcpy(s_hist[slot].user_text, is_push ? "[Muse 推播]" : (s_last_heard[0] ? s_last_heard : "(語音對話)"), sizeof(s_hist[slot].user_text));
        strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
    } else {
        int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
        const bool latest_is_push = (s_hist[latest].source == kSrcPushText || s_hist[latest].source == kSrcPushImage);
        if (is_push || latest_is_push ||
            (s_hist[latest].reply_text[0] &&
             strncmp(s_hist[latest].reply_text, reply, strlen(s_hist[latest].reply_text)) != 0 &&
             strncmp(reply, s_hist[latest].reply_text, strlen(reply)) != 0 &&
             strcmp(s_hist[latest].user_text, "(語音對話)") != 0 &&
             s_last_sent[0] == '\0')) {
            /* Always isolate push turns from chat slots: open a new slot. */
            sd_archive_latest_if_ready();
            int slot = s_hist_head;
            s_hist_head = (s_hist_head + 1) % kMaxHistoryTurns;
            if (s_hist_count < kMaxHistoryTurns) ++s_hist_count;
            memset(&s_hist[slot], 0, sizeof(ChatTurn));
            s_hist[slot].source = is_push ? kSrcPushText : kSrcChat;
            s_hist[slot].seq_id = s_hist_next_seq++;
            s_hist[slot].ts = (int64_t)time(NULL);
            strlcpy(s_hist[slot].user_text, is_push ? "[Muse 推播]" : (s_last_heard[0] ? s_last_heard : "(語音對話)"), sizeof(s_hist[slot].user_text));
            strlcpy(s_hist[slot].reply_text, reply, sizeof(s_hist[slot].reply_text));
        } else {
            strlcpy(s_hist[latest].reply_text, reply, sizeof(s_hist[latest].reply_text));
        }
    }
    history_mark_dirty();
    hist_unlock();
    s_ctx_learner.learnFromReply(reply);
    s_kbd.setReplyHintUcs2(taurus_viterbi::lastUtf8Ucs2(reply, strlen(reply)));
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

/* UX-2: Render a cached 4-gray .g4 image letterboxed inside (dx, dy, dw, dh).
 * Returns true if the image was loaded and drawn, false to fall back to text. */
static bool draw_chat_g4_scaled(freeink::ui::DisplayTarget *t, const char *path,
                                int dx, int dy, int dw, int dh)
{
    if (!t || !path || !path[0] || dw < 24 || dh < 24) return false;
    uint8_t *bits = nullptr;
    int sw = 0, sh = 0;
    if (!sticky_push_load_image_bits(path, &bits, &sw, &sh) || !bits ||
        sw <= 0 || sh <= 0 || sw > 2048 || sh > 2048) {
        if (bits) free(bits);
        return false;
    }
    const size_t stride = (size_t)((sw + 7) / 8);
    const size_t plane = stride * (size_t)sh;
    const uint8_t *lsb_p = bits;
    const uint8_t *msb_p = bits + plane;
    auto sample_level = [&](int sx, int sy) -> int {
        if (sx < 0) sx = 0; else if (sx >= sw) sx = sw - 1;
        if (sy < 0) sy = 0; else if (sy >= sh) sy = sh - 1;
        const size_t byte_idx = (size_t)sy * stride + (size_t)(sx >> 3);
        const uint8_t mask = (uint8_t)(0x80u >> (sx & 7));
        const int msb = (msb_p[byte_idx] & mask) ? 1 : 0;
        const int lsb = (lsb_p[byte_idx] & mask) ? 1 : 0;
        return 3 - ((msb << 1) | lsb); /* 0:Black, 1:DarkGray, 2:LightGray, 3:White */
    };
    int rw = dw;
    int rh = (int)(((int64_t)dw * sh) / sw);
    if (rh > dh) {
        rh = dh;
        rw = (int)(((int64_t)dh * sw) / sh);
    }
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    const int ox = dx + (dw - rw) / 2;
    const int oy = dy + (dh - rh) / 2;
    const Color g_cols[4] = {Color::Black, Color::DarkGray, Color::LightGray, Color::White};
    for (int y = 0; y < rh; ++y) {
        int sy0 = (int)(((int64_t)y * sh) / rh);
        int sy1 = (int)(((int64_t)(y + 1) * sh) / rh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > sh) sy1 = sh;
        int run_start = 0;
        int run_col = -1;
        for (int x = 0; x < rw; ++x) {
            int sx0 = (int)(((int64_t)x * sw) / rw);
            int sx1 = (int)(((int64_t)(x + 1) * sw) / rw);
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > sw) sx1 = sw;
            int sum = 0, cnt = 0;
            for (int sy = sy0; sy < sy1; ++sy) {
                for (int sx = sx0; sx < sx1; ++sx) {
                    sum += sample_level(sx, sy);
                    ++cnt;
                }
            }
            int col = (cnt > 0) ? ((sum + cnt / 2) / cnt) : 3;
            if (col < 0) col = 0; else if (col > 3) col = 3;
            if (col != run_col) {
                if (run_col >= 0 && run_col < 3) {
                    t->fill(Rect{(int16_t)(ox + run_start), (int16_t)(oy + y),
                                 (int16_t)(x - run_start), 1}, Paint::solid(g_cols[run_col]));
                }
                run_col = col;
                run_start = x;
            }
        }
        if (run_col >= 0 && run_col < 3) {
            t->fill(Rect{(int16_t)(ox + run_start), (int16_t)(oy + y),
                         (int16_t)(rw - run_start), 1}, Paint::solid(g_cols[run_col]));
        }
    }
    t->stroke(Rect{(int16_t)ox, (int16_t)oy, (int16_t)rw, (int16_t)rh}, Paint::solid(Color::DarkGray), 1);
    free(bits);
    return true;
}

/* Measure rendered width of a single UTF-8 character with active Markdown style. */
static int md_glyph_width(FontId font, const char *p, size_t clen, uint32_t cp, uint8_t style)
{
    char tmp[8] = {};
    if (clen >= sizeof(tmp)) clen = sizeof(tmp) - 1;
    memcpy(tmp, p, clen);
    int w = text_width(font, tmp);
    if (w <= 0) w = (cp >= 0x80u) ? ((font == FONT_M28) ? 28 : (font == FONT_M16 ? 16 : 22))
                                  : ((font == FONT_M28) ? 14 : (font == FONT_M16 ? 8 : 10));
    if (style & muse_eink_md::STYLE_BOLD) w += 1;
    return w;
}

/* Layout, paginate, and optionally render Markdown subset text into (x0, y0, max_w, max_h).
 * Both pagination and drawing share this exact width/height walk so wraps never drift.
 * Returns total page count (>= 1). */
/* Plan A: Fixed 72x72 mascot avatar slot for taurus_chat with low-framerate keyframe feedback. */
static int64_t s_avatar_happy_until_us = 0;
static int64_t s_avatar_think_last_us = 0;
static uint8_t s_avatar_think_frame = 0;
static int64_t s_avatar_speak_last_us = 0;
static uint8_t s_avatar_speak_step = 0;   /* 0..2 active gesture, 3 = settled smile */
static bool s_avatar_speak_active = false;
static uint8_t s_avatar_partial_count = 0;

static void avatar_trigger_speak_anim(void)
{
    s_avatar_speak_active = true;
    s_avatar_speak_step = 0;
    s_avatar_speak_last_us = esp_timer_get_time();
}

/* Reuses the official pixel-art mascot renderer from muse_eink_ui.cpp inside a fixed rounded slot. */
[[maybe_unused]] static void draw_chat_mascot_slot(freeink::ui::DisplayTarget *t, int ax, int ay, int sz,
                                  bool thinking, bool listening, bool disconnected, bool happy)
{
    (void)thinking;
    (void)listening;
    if (!t || sz < 48) return;
    t->fill(Rect{(int16_t)ax, (int16_t)ay, (int16_t)sz, (int16_t)sz}, Paint::solid(Color::White), 10);
    t->stroke(Rect{(int16_t)ax, (int16_t)ay, (int16_t)sz, (int16_t)sz}, Paint::solid(Color::Black), 1, 10);
    draw_muse_avatar_at(ax + sz / 2, ay + sz / 2, sz - 6);
    if (disconnected) {
        draw_text(ax + sz - 18, ay + 2, FONT_M14, "X", Color::Black);
    } else if (happy) {
        const int hx = ax + sz - 12, hy = ay + 10;
        t->fill(Rect{(int16_t)(hx - 3), (int16_t)(hy - 2), 3, 3}, Paint::solid(Color::Black), 1);
        t->fill(Rect{(int16_t)(hx), (int16_t)(hy - 2), 3, 3}, Paint::solid(Color::Black), 1);
        t->fill(Rect{(int16_t)(hx - 2), (int16_t)hy, 4, 2}, Paint::solid(Color::Black));
    }
}

static int md_layout_and_draw(freeink::ui::DisplayTarget *t, const char *text,
                              int x0, int y0, int max_w, int max_h, int base_gap,
                              int target_page, bool do_draw)
{
    if (!text || !text[0] || max_w < 40 || max_h < 20) return 1;
    const int lh16 = line_height(FONT_M16);
    const int lh20 = line_height(FONT_M20);
    const int lh28 = line_height(FONT_M28);
    int cur_page = 0;
    int cur_y = y0;

    auto ensure_fit = [&](int h_needed) {
        if (cur_y > y0 && (cur_y + h_needed) > (y0 + max_h)) {
            ++cur_page;
            cur_y = y0;
        }
    };

    const char *p_doc = text;
    while (*p_doc) {
        const char *nl = strchr(p_doc, '\n');
        size_t raw_len = nl ? static_cast<size_t>(nl - p_doc) : strlen(p_doc);
        size_t line_len = raw_len;
        while (line_len > 0 && p_doc[line_len - 1] == '\r') --line_len;

        if (line_len == 0) {
            /* Blank paragraph line */
            ensure_fit(lh20 / 2 + base_gap);
            cur_y += lh20 / 2 + base_gap;
            if (!nl) break;
            p_doc = nl + 1;
            continue;
        }

        const muse_eink_md::BlockInfo blk = muse_eink_md::parse_block(p_doc, line_len);
        if (blk.kind == muse_eink_md::BlockKind::Rule) {
            const int rule_h = base_gap + 10;
            ensure_fit(rule_h);
            if (do_draw && t && cur_page == target_page) {
                t->fill(Rect{(int16_t)x0, (int16_t)(cur_y + rule_h / 2), (int16_t)max_w, 2},
                        Paint::solid(Color::DarkGray));
            }
            cur_y += rule_h;
            if (!nl) break;
            p_doc = nl + 1;
            continue;
        }

        FontId base_font = FONT_M20;
        int base_lh = lh20;
        int indent = 0;
        int extra_top = 0;
        int extra_bot = base_gap;
        uint8_t base_style = muse_eink_md::STYLE_NONE;
        Color base_color = Color::Black;

        if (blk.kind == muse_eink_md::BlockKind::H1) {
            base_font = FONT_M28;
            base_lh = lh28;
            base_style = muse_eink_md::STYLE_BOLD;
            extra_top = (cur_y > y0) ? 4 : 0;
            extra_bot = base_gap + 4;
        } else if (blk.kind == muse_eink_md::BlockKind::H2) {
            base_font = FONT_M20;
            base_lh = lh20;
            base_style = muse_eink_md::STYLE_BOLD;
            extra_top = (cur_y > y0) ? 2 : 0;
            extra_bot = base_gap + 2;
        } else if (blk.kind == muse_eink_md::BlockKind::H3) {
            base_font = FONT_M16;
            base_lh = lh16;
            base_style = muse_eink_md::STYLE_BOLD;
            extra_top = (cur_y > y0) ? 2 : 0;
            extra_bot = base_gap;
        } else if (blk.kind == muse_eink_md::BlockKind::Bullet) {
            indent = 20 + (int)blk.indent_level * 18;
        } else if (blk.kind == muse_eink_md::BlockKind::Numbered) {
            int lw = text_width(FONT_M20, blk.num_label) + 8;
            indent = ((lw < 24) ? 24 : (lw > 56 ? 56 : lw)) + (int)blk.indent_level * 18;
        } else if (blk.kind == muse_eink_md::BlockKind::Quote) {
            indent = 16;
            base_color = Color::DarkGray;
        }

        cur_y += extra_top;
        const int wrap_w = (max_w - indent > 24) ? (max_w - indent) : max_w;
        const int content_x = x0 + indent;

        muse_eink_md::Span spans[32];
        const size_t n_spans = muse_eink_md::parse_inline_spans(blk.content, blk.content_len, spans, 32);

        bool first_visual_line = true;
        int line_x = content_x;
        bool line_started = false;

        auto begin_visual_line = [&]() {
            ensure_fit(base_lh + extra_bot);
            if (do_draw && t && cur_page == target_page) {
                if (blk.kind == muse_eink_md::BlockKind::Quote) {
                    t->fill(Rect{(int16_t)(x0 + 3), (int16_t)cur_y, 3, (int16_t)(base_lh + 2)},
                            Paint::solid(Color::DarkGray));
                } else if (first_visual_line && blk.kind == muse_eink_md::BlockKind::Bullet) {
                    const int bx = x0 + 6 + (int)blk.indent_level * 18;
                    if (blk.indent_level > 0) {
                        t->stroke(Rect{(int16_t)bx, (int16_t)(cur_y + base_lh / 2 - 3), 5, 5},
                                  Paint::solid(Color::Black), 1);
                    } else {
                        t->fill(Rect{(int16_t)bx, (int16_t)(cur_y + base_lh / 2 - 3), 6, 6},
                                Paint::solid(Color::Black));
                    }
                } else if (first_visual_line && blk.kind == muse_eink_md::BlockKind::Numbered) {
                    draw_text(x0 + (int)blk.indent_level * 18, cur_y, FONT_M20, blk.num_label, Color::Black);
                }
            }
            line_x = content_x;
            line_started = true;
            first_visual_line = false;
        };

        auto end_visual_line = [&]() {
            cur_y += base_lh + base_gap;
            line_started = false;
        };

        if (n_spans == 0) {
            begin_visual_line();
            end_visual_line();
        } else {
            for (size_t si = 0; si < n_spans; ++si) {
                const uint8_t st = static_cast<uint8_t>(base_style | spans[si].style);
                const bool is_code = (st & muse_eink_md::STYLE_CODE) != 0;
                const FontId f = is_code ? static_cast<FontId>(FONT_M16) : base_font;
                const int flh = is_code ? lh16 : base_lh;
                const int y_off = is_code ? ((base_lh - lh16) / 2) : 0;
                const Color col = base_color;

                const char *sp = spans[si].ptr;
                const char *send = spans[si].ptr + spans[si].len;
                bool code_pad_left = is_code;
                const bool is_italic = (st & muse_eink_md::STYLE_ITALIC) != 0;
                const bool is_strike = (st & muse_eink_md::STYLE_STRIKE) != 0;
                const bool is_link = (st & muse_eink_md::STYLE_LINK) != 0;
                int run_x0 = -1, run_x1 = -1, run_ty = 0;

                auto flush_run_fx = [&]() {
                    if (do_draw && t && cur_page == target_page && run_x0 >= 0 && run_x1 > run_x0) {
                        const int rw = run_x1 - run_x0;
                        if (is_italic) {
                            const int shear_px = (flh >= 24) ? 8 : ((flh >= 18) ? 6 : 4);
                            shear_rect_oblique(run_x0, run_ty, rw, flh, shear_px);
                        }
                        if (is_strike) {
                            t->fill(Rect{(int16_t)run_x0, (int16_t)(run_ty + flh / 2), (int16_t)rw, 2},
                                    Paint::solid(Color::Black));
                        }
                        if (is_link) {
                            t->fill(Rect{(int16_t)run_x0, (int16_t)(run_ty + flh - 2), (int16_t)rw, 1},
                                    Paint::solid(Color::Black));
                        }
                    }
                    run_x0 = -1;
                    run_x1 = -1;
                };

                while (sp < send) {
                    if (!line_started) begin_visual_line();
                    uint32_t cp = 0;
                    size_t clen = utf8_next(sp, &cp);
                    if (sp + clen > send) clen = static_cast<size_t>(send - sp);
                    if (clen == 0) break;

                    const int gw = md_glyph_width(f, sp, clen, cp, st);
                    const int extra_pad = (code_pad_left ? 3 : 0) + ((is_code && (sp + clen >= send)) ? 3 : 0);
                    if (line_x + gw + extra_pad > content_x + wrap_w && line_x > content_x) {
                        flush_run_fx();
                        end_visual_line();
                        begin_visual_line();
                        code_pad_left = is_code;
                    }
                    const int draw_x = line_x + (code_pad_left ? 3 : 0);
                    const int ty = cur_y + y_off;
                    if (run_x0 < 0) { run_x0 = draw_x; run_ty = ty; }
                    if (do_draw && t && cur_page == target_page) {
                        if (is_code) {
                            t->fill(Rect{(int16_t)line_x, (int16_t)(cur_y + 1),
                                         (int16_t)(gw + (code_pad_left ? 3 : 0) + ((sp + clen >= send) ? 3 : 0)),
                                         (int16_t)(base_lh - 2)},
                                    Paint::solid(Color::LightGray));
                        }
                        char tmp[8] = {};
                        if (clen < sizeof(tmp)) {
                            memcpy(tmp, sp, clen);
                            draw_text(draw_x, ty, f, tmp, is_code ? Color::Black : col);
                            if (st & muse_eink_md::STYLE_BOLD) {
                                draw_text(draw_x + 1, ty, f, tmp, is_code ? Color::Black : col);
                            }
                        }
                    }
                    run_x1 = draw_x + gw;
                    line_x = draw_x + gw + ((is_code && (sp + clen >= send)) ? 3 : 0);
                    code_pad_left = false;
                    sp += clen;
                }
                flush_run_fx();
            }
            if (line_started) end_visual_line();
        }
        cur_y += (extra_bot > base_gap) ? (extra_bot - base_gap) : 0;

        if (!nl) break;
        p_doc = nl + 1;
    }
    return cur_page + 1;
}

static int paginate_reply(const char *text, FontId font, int width_px, int max_lines,
                          int page, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return 1;
    out[0] = '\0';
    if (!text || !text[0] || max_lines < 1 || width_px < 40) return 1;

    static constexpr int kMaxPages = 48;
    struct PaginateCache {
        FontId font = FONT_M20;
        int width_px = 0;
        int max_lines = 0;
        size_t text_len = 0;
        uint32_t text_hash = 0;
        int npages = 0;
        uint16_t offsets[kMaxPages + 1] = {};
        bool valid = false;
    };
    static PaginateCache s_pc;

    const size_t text_len = strlen(text);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < text_len; ++i) {
        h ^= static_cast<unsigned char>(text[i]);
        h *= 16777619u;
    }

    const bool can_cache = (text_len <= 65535u);
    const bool hit = can_cache && s_pc.valid && s_pc.font == font &&
                     s_pc.width_px == width_px && s_pc.max_lines == max_lines &&
                     s_pc.text_len == text_len && s_pc.text_hash == h;

    uint16_t local_offsets[kMaxPages + 1] = {};
    const uint16_t *offsets = nullptr;
    const char *starts_uncached[kMaxPages + 1] = {};
    int npages = 0;

    if (hit) {
        npages = s_pc.npages;
        offsets = s_pc.offsets;
    } else {
        const char *p = text;
        while (*p && npages < kMaxPages) {
            if (can_cache) local_offsets[npages] = static_cast<uint16_t>(p - text);
            else starts_uncached[npages] = p;
            ++npages;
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
        if (can_cache) {
            local_offsets[npages] = static_cast<uint16_t>(p - text);
            if (npages < 1) npages = 1;
            s_pc.font = font;
            s_pc.width_px = width_px;
            s_pc.max_lines = max_lines;
            s_pc.text_len = text_len;
            s_pc.text_hash = h;
            s_pc.npages = npages;
            memcpy(s_pc.offsets, local_offsets, sizeof(s_pc.offsets));
            s_pc.valid = true;
            offsets = s_pc.offsets;
        } else {
            starts_uncached[npages] = p;
            if (npages < 1) npages = 1;
        }
    }

    if (page < 0) page = 0;
    if (page >= npages) page = npages - 1;
    const char *seg_start = offsets ? (text + offsets[page]) : starts_uncached[page];
    const char *seg_end = offsets ? (text + offsets[page + 1]) : starts_uncached[page + 1];
    size_t len = static_cast<size_t>(seg_end - seg_start);
    if (len >= out_cap) {
        len = out_cap - 1;
        while (len > 0 && (static_cast<unsigned char>(seg_start[len]) & 0xC0u) == 0x80u) {
            --len;
        }
    }
    memcpy(out, seg_start, len);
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
    if (muse_eink_util::ScopedNvsHandle h("taurus_mru", NVS_READONLY); h) {
        for (int i = 0; i < 3; ++i) {
            char key[8];
            snprintf(key, sizeof(key), "p%d", i);
            size_t len = sizeof(s_mru[0]);
            if (nvs_get_str(h, key, s_mru[s_mru_count], &len) == ESP_OK && s_mru[s_mru_count][0]) {
                ++s_mru_count;
            }
        }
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
    muse_eink_util::copy_utf8_safe(s_mru[0], sizeof(s_mru[0]), phrase);
    if (muse_eink_util::ScopedNvsHandle h("taurus_mru", NVS_READWRITE); h) {
        for (size_t i = 0; i < s_mru_count; ++i) {
            char key[16];
            snprintf(key, sizeof(key), "p%u", (unsigned)(i & 3u));
            nvs_set_str(h, key, s_mru[i]);
        }
        nvs_commit(h);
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
        char ctxScratch[8][24]{};
        size_t cnt = taurus_phrase::lookupAssocContext(txt, ctx, kMaxBarItems, &s_sd_phrases, &s_ctx_learner, ctxScratch, 8);
        for (size_t i = 0; i < cnt && s_bar_count < kMaxBarItems; ++i) {
            muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), ctx[i]);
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
                    if (!dup) muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], 16u, tmp[i]);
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
            if (!dup) muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), s_nvs_qr_items[i]);
        }
    } else if (s_sd_prompt_count > 0) {
        for (size_t i = 0; i < s_mru_count && i < 2 && s_bar_count < kMaxBarItems; ++i) {
            muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), s_mru[i]);
        }
        for (size_t i = 0; i < s_sd_prompt_count && s_bar_count < kMaxBarItems; ++i) {
            bool dup = false;
            for (size_t j = 0; j < s_bar_count; ++j) {
                if (strcmp(s_bar_items[j], s_sd_prompts[i]) == 0) { dup = true; break; }
            }
            if (!dup) muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), s_sd_prompts[i]);
        }
    } else {
        for (size_t i = 0; i < s_mru_count && i < 2 && s_bar_count < kMaxBarItems; ++i) {
            muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), s_mru[i]);
        }
        const bool has_reply = (s_last_captured_reply && s_last_captured_reply[0] != '\0');
        const char *const *qlist = has_reply ? taurus_phrase::kQuickPromptsReply : taurus_phrase::kQuickPromptsIdle;
        const size_t qcnt = has_reply ? taurus_phrase::kQuickPromptReplyCount : taurus_phrase::kQuickPromptIdleCount;
        for (size_t i = 0; i < qcnt && s_bar_count < kMaxBarItems; ++i) {
            bool dup = false;
            for (size_t j = 0; j < s_bar_count; ++j) {
                if (strcmp(s_bar_items[j], qlist[i]) == 0) { dup = true; break; }
            }
            if (!dup) muse_eink_util::copy_utf8_safe(s_bar_items[s_bar_count++], sizeof(s_bar_items[0]), qlist[i]);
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
    uint32_t stroke_gen;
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
    if (muse_eink_util::ScopedNvsHandle h("taurus_ime", NVS_READONLY); h) {
        size_t len = cap;
        if (nvs_get_str(h, "hw_url", out, &len) != ESP_OK) out[0] = '\0';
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
    const bool valid_lan_scheme = (strncasecmp(req->lan_url, "http://", 7) == 0 ||
                                   strncasecmp(req->lan_url, "https://", 8) == 0);
    if (valid_lan_scheme && req->lan_payload[0]) {
        req->resp_len = 0;
        req->resp[0] = '\0';
        req->resp_truncated = false;
        esp_http_client_config_t lcfg = muse_http_util::make_http_config(req->lan_url, 1500, 0, 0);
        lcfg.method = HTTP_METHOD_POST;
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
        esp_http_client_config_t cfg = muse_http_util::make_http_config(
            "https://inputtools.google.com/request?ime=handwriting&app=mobilesearch&cs=1&oe=UTF-8",
            kCloudHwTimeoutMs, 0, 0);
        cfg.method = HTTP_METHOD_POST;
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
            cJSON *jroot = cJSON_ParseWithLength(req->resp, req->resp_len);
            if (jroot) {
                cJSON *arr = nullptr;
                if (from_lan) {
                    arr = cJSON_GetObjectItem(jroot, "candidates");
                } else if (cJSON_IsArray(jroot) && cJSON_GetArraySize(jroot) >= 2) {
                    cJSON *r1 = cJSON_GetArrayItem(jroot, 1);
                    cJSON *r10 = (cJSON_IsArray(r1) && cJSON_GetArraySize(r1) >= 1) ? cJSON_GetArrayItem(r1, 0) : nullptr;
                    if (cJSON_IsArray(r10) && cJSON_GetArraySize(r10) >= 2) {
                        arr = cJSON_GetArrayItem(r10, 1);
                    }
                }
                if (cJSON_IsArray(arr)) {
                    char cands[sticky_handwriting::kMaxCands][16] = {};
                    const char *ptrs[sticky_handwriting::kMaxCands] = {};
                    size_t cnt = 0;
                    int an = cJSON_GetArraySize(arr);
                    for (int ai = 0; ai < an && cnt < sticky_handwriting::kMaxCands; ++ai) {
                        cJSON *it = cJSON_GetArrayItem(arr, ai);
                        if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                            muse_eink_util::copy_utf8_safe(cands[cnt], sizeof(cands[0]), it->valuestring);
                            if (cands[cnt][0]) {
                                ptrs[cnt] = cands[cnt];
                                ++cnt;
                            }
                        }
                    }
                    if (cnt > 0) {
                        s_hw.setCandidates(ptrs, cnt);
                        parsed_cloud = true;
                    }
                }
                cJSON_Delete(jroot);
            }
        }
        const bool same_gen = (s_hw.strokeGen() == req->stroke_gen);
        if (same_gen) {
            if (parsed_cloud) {
                s_hw_status.store((uint8_t)HwNetStatus::CloudOk);
            } else {
                ESP_LOGW(TAG, "Cloud handwriting timeout/offline, using local $1 fallback");
                s_hw.recognizeOffline();
                s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
            }
        } else {
            ESP_LOGD(TAG, "Discarding stale hw cloud result (gen %u != cur %u)",
                     (unsigned)req->stroke_gen, (unsigned)s_hw.strokeGen());
            if (s_hw_status.load() == (uint8_t)HwNetStatus::CloudBusy) {
                s_hw_status.store((uint8_t)HwNetStatus::Idle);
            }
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

static void start_cloud_handwriting(int padW, int padH, uint32_t stroke_gen)
{
    if (s_hw_busy.exchange(true)) return;
    HwCloudReq *req = static_cast<HwCloudReq *>(muse_eink_util::psram_calloc(1, sizeof(HwCloudReq)));
    if (!req) req = static_cast<HwCloudReq *>(calloc(1, sizeof(HwCloudReq)));
    if (!req) {
        s_hw_busy.store(false);
        s_hw.recognizeOffline();
        s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        return;
    }
    req->stroke_gen = stroke_gen;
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
    if (xTaskCreateWithCaps(hw_cloud_task, "hw_zh_tw", 8192, req, 3, nullptr,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
        xTaskCreate(hw_cloud_task, "hw_zh_tw", 8192, req, 3, nullptr) != pdPASS) {
        s_hw_busy.store(false);
        s_hw_status.store((uint8_t)HwNetStatus::OfflineFallback);
        free(req);
        s_hw.recognizeOffline();
    }
}

static void send_prompt_to_muse(const char *txt)
{
    if (!txt || !txt[0]) return;
    muse_eink_util::copy_utf8_safe(s_last_sent, sizeof(s_last_sent), txt);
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
    static SemaphoreHandle_t s_init_mtx = nullptr;
    static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
    static std::atomic<bool> s_inited_atomic{false};
    if (s_inited_atomic.load(std::memory_order_acquire)) return;
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_init_mtx, s_init_mux);
    if (mtx) xSemaphoreTake(mtx, portMAX_DELAY);
    if (s_inited_atomic.load(std::memory_order_acquire)) {
        if (mtx) xSemaphoreGive(mtx);
        return;
    }
    s_inited = true;
    static portMUX_TYPE s_hw_mux = portMUX_INITIALIZER_UNLOCKED;
    muse_eink_util::ensure_mutex(s_hw_mutex, s_hw_mux);
    hist_lock();
    if (!s_hist) {
        s_hist = static_cast<ChatTurn *>(
            muse_eink_util::psram_calloc(kMaxHistoryTurns, sizeof(ChatTurn)));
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
    hist_unlock();
    /* Sync embedded Zhuyin dict into shared /storage LittleFS partition if absent */
    {
#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
        const size_t dict_len = static_cast<size_t>(sticky_zhuyin_dict_bin_end - sticky_zhuyin_dict_bin_start);
        uint8_t magic[4] = {};
        if (!sticky_flash_assets::readZhuyinDict(magic, sizeof(magic)) || memcmp(magic, "SZHY", 4) != 0) {
            if (sticky_flash_assets::writeZhuyinDict(sticky_zhuyin_dict_bin_start, dict_len)) {
                ESP_LOGI(TAG, "Mirrored shared Zhuyin dict (%u B) to /storage LittleFS", (unsigned)dict_len);
            }
        }
#else
        sticky_flash_assets::ensureDirs();
#endif
        if (muse_eink_util::ScopedNvsHandle nh("sticky_boot", NVS_READWRITE); nh) {
            uint8_t loc = 0;
            if (nvs_get_u8(nh, "locale", &loc) != ESP_OK) {
                nvs_set_u8(nh, "locale", 0);
                nvs_commit(nh);
            }
        }
    }
    s_kbd.init((int16_t)g_w, (int16_t)g_h, nullptr, nullptr);
    s_kbd.setGlyphFilter(font_has_glyph);
    s_kbd.setAllowHandwriting(true);
    s_kbd.setLayer(sticky_keyboard::Layer::Zhuyin);
    update_quick_bar();
    s_inited_atomic.store(true, std::memory_order_release);
    if (mtx) xSemaphoreGive(mtx);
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

static void reload_ctx_dict_on_ui(void)
{
    s_ctx_learner.clear();
    s_mru_loaded = false;
    bool got_mru = false;
    if (muse_eink_util::ScopedNvsHandle h("taurus_ime", NVS_READONLY); h) {
        char *buf = static_cast<char *>(muse_eink_util::psram_calloc(1, 2048));
        if (!buf) buf = static_cast<char *>(calloc(1, 2048));
        if (buf) {
            size_t len = 2048;
            if (nvs_get_str(h, "mru_v2", buf, &len) == ESP_OK && buf[0]) {
                s_kbd.importMru(buf);
                got_mru = true;
            }
            buf[0] = '\0';
            len = 2048;
            if (nvs_get_str(h, "ctx_v1", buf, &len) == ESP_OK && buf[0]) {
                s_ctx_learner.importCsv(buf);
            }
            heap_caps_free(buf);
        }
    }
    if (!got_mru) s_kbd.importMru("");
}

static void load_keyboard_resources(void)
{
    if (s_kbd_res_loaded) return;
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool dict_ok = s_dict.isLoadedFromBinary();
    if (!dict_ok)
    {
        uint8_t *sdBuf = static_cast<uint8_t *>(
            muse_eink_util::psram_malloc(sticky_keyboard::ZhuyinDict::kMaxDictBytes));
        if (sdBuf) {
            size_t sdLen = 0;
            if (sd_read_zhuyin_dict(sdBuf, sticky_keyboard::ZhuyinDict::kMaxDictBytes, &sdLen)) {
                dict_ok = s_dict.attachOwnedBuffer(sdBuf, sdLen);
                if (dict_ok) sdBuf = nullptr;
            }
            if (sdBuf) heap_caps_free(sdBuf);
        }
    }
    if (!dict_ok) {
        uint8_t *lfsBuf = nullptr;
        size_t lfsLen = 0;
        if (sticky_flash_assets::loadFileToPsram(sticky_flash_assets::kZhuyinDictPath, &lfsBuf, &lfsLen,
                                                 sticky_keyboard::ZhuyinDict::kMaxDictBytes)) {
            dict_ok = s_dict.attachOwnedBuffer(lfsBuf, lfsLen);
            if (!dict_ok) sticky_flash_assets::freePsramBuf(lfsBuf);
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
    /* Restore NVS learned MRU + context words (clear stale in-memory state if keys erased) */
    {
        bool got_mru = false;
        bool got_ctx = false;
        if (muse_eink_util::ScopedNvsHandle h("taurus_ime", NVS_READONLY); h) {
            static constexpr size_t kNvsLearnBufCap = 2048;
            char *buf = static_cast<char *>(muse_eink_util::psram_calloc(1, kNvsLearnBufCap));
            if (!buf) buf = static_cast<char *>(calloc(1, kNvsLearnBufCap));
            if (buf) {
                size_t len = kNvsLearnBufCap;
                if (nvs_get_str(h, "mru_v2", buf, &len) == ESP_OK && buf[0]) {
                    s_kbd.importMru(buf);
                    got_mru = true;
                }
                buf[0] = '\0';
                len = kNvsLearnBufCap;
                if (nvs_get_str(h, "ctx_v1", buf, &len) == ESP_OK && buf[0]) {
                    s_ctx_learner.importCsv(buf);
                    got_ctx = true;
                }
                heap_caps_free(buf);
            }
        }
        if (!got_mru) s_kbd.importMru("");
        if (!got_ctx) s_ctx_learner.importCsv("");
    }
    s_kbd.setDict(dict_ok ? &s_dict : nullptr);
    s_kbd.setGlyphFilter(font_has_glyph);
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
                muse_eink_util::copy_utf8_safe(s_sd_prompts[s_sd_prompt_count++], sizeof(s_sd_prompts[0]), line);
            }
        }
        fclose(qf);
    }
    if (!s_viterbi_ime.isLoaded()) {
        if (s_viterbi_ime.loadFromSdOrStorage()) {
            ESP_LOGI(TAG, "Loaded Viterbi IME v2 into PSRAM (%u entries)",
                     (unsigned)s_viterbi_ime.entryCount());
        }
    }
    /* P0-5: always re-attach resident Viterbi IME after unload_keyboard_resources() */
    s_kbd.setViterbiIme(s_viterbi_ime.isLoaded() ? &s_viterbi_ime : nullptr);
    s_kbd_res_loaded = true;
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Keyboard PSRAM loaded (free %u -> %u B)", (unsigned)psram_before, (unsigned)psram_after);
}

static void unload_keyboard_resources(void)
{
    if (!s_kbd_res_loaded) return;
    if (sticky_settings_kb_learning()) {
        if (muse_eink_util::ScopedNvsHandle h("taurus_ime", NVS_READWRITE); h) {
            static constexpr size_t kNvsLearnBufCap = 2048;
            char *buf = static_cast<char *>(muse_eink_util::psram_calloc(1, kNvsLearnBufCap));
            if (!buf) buf = static_cast<char *>(calloc(1, kNvsLearnBufCap));
            if (buf) {
                if (s_kbd.exportMru(buf, kNvsLearnBufCap) > 0) nvs_set_str(h, "mru_v2", buf);
                else nvs_erase_key(h, "mru_v2");
                if (s_ctx_learner.exportCsv(buf, kNvsLearnBufCap) > 0) nvs_set_str(h, "ctx_v1", buf);
                else nvs_erase_key(h, "ctx_v1");
                heap_caps_free(buf);
            }
            nvs_commit(h);
        }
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
    if (!s_push_card_active && !s_push_open_requested.load()) {
        s_unread_ext_count.store(0);
    }
    ensure_init();
    taurus_chat_apply_ext_queue_on_ui();
    load_keyboard_resources();
    s_open = true;
    s_open_atomic.store(true);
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
    if (!s_push_card_active && !s_push_open_requested.load()) {
        s_unread_ext_count.store(0);
    }
    ensure_init();
    taurus_chat_apply_ext_queue_on_ui();
    s_open = true;
    s_open_atomic.store(true);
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
    hist_lock();
    sd_archive_latest_if_ready();
    const int cur_off = s_hist_mode ? s_hist_view_idx : 0;
    if (s_hist && s_hist_count > 0 && cur_off >= 0 && cur_off < s_hist_count) {
        int idx = (s_hist_head - 1 - cur_off + kMaxHistoryTurns * 2) % kMaxHistoryTurns;
        if (s_hist[idx].flags & kFlagUnread) {
            s_hist[idx].flags &= ~kFlagUnread;
            history_mark_dirty();
        }
    }
    if (s_hist_dirty.load(std::memory_order_acquire)) {
        history_save_disk();
    }
    hist_unlock();
    if (s_voice_active) {
        muse_input_touch_talk(false);
        s_voice_active = false;
    }
    s_push_card_active = false;
    s_push_expire_us = 0;
    s_avatar_happy_until_us = 0;
    s_avatar_speak_active = false;
    s_avatar_partial_count = 0;
    s_open = false;
    s_open_atomic.store(false);
    s_hist_mode = false;
    s_pressed_rect.valid = false;
    s_bs_down = false;
    unload_keyboard_resources();
    navigation_changed();
    request_draw();
}

bool taurus_chat_is_open(void) { return s_open_atomic.load(); }

bool taurus_chat_in_handwriting(void)
{
    return s_open && s_kbd.layer() == sticky_keyboard::Layer::Handwriting;
}

bool taurus_chat_want_hold_tick(void)
{
    return s_open && s_bs_down;
}

static int hist_total_count_unlocked_sd(void)
{
    hist_lock();
    const int mem_cnt = s_hist_count;
    hist_unlock();
    const int sd_cnt = (int)sd_chat_idx_count();
    return (sd_cnt > mem_cnt) ? sd_cnt : mem_cnt;
}

static int hist_step_filtered(int cur_idx, int dir, int total, uint8_t filter)
{
    if (total <= 0) return 0;
    if (filter == 0) {
        int nxt = cur_idx + dir;
        if (nxt < 0) nxt = 0;
        if (nxt >= total) nxt = total - 1;
        return nxt;
    }
    const int step = (dir >= 0) ? 1 : -1;
    static ChatTurn *s_filter_tmp = nullptr;
    if (!s_filter_tmp) {
        s_filter_tmp = static_cast<ChatTurn *>(muse_eink_util::psram_calloc(1, sizeof(ChatTurn)));
        if (!s_filter_tmp) s_filter_tmp = static_cast<ChatTurn *>(calloc(1, sizeof(ChatTurn)));
    }
    ChatTurn *tmp = s_filter_tmp;
    for (int i = cur_idx + step; i >= 0 && i < total; i += step) {
        uint8_t src = 0;
        bool ok = false;
        hist_lock();
        if (s_hist && i < s_hist_count) {
            const ChatTurn *t = history_get_turn(i);
            if (t) { src = t->source; ok = true; }
        }
        hist_unlock();
        if (!ok && tmp && sd_chat_read_turn((uint32_t)i, tmp)) {
            src = tmp->source;
            ok = true;
        }
        if (ok && hist_turn_matches_filter(src, filter)) return i;
    }
    return cur_idx;
}

void taurus_chat_screen(Screen &screen, const char *muse_state, const char *muse_caption, bool thinking)
{
    (void)screen;
    ensure_init();
    taurus_chat_apply_ext_queue_on_ui();
    freeink::ui::DisplayTarget *t = target();
    if (!t) return;

    if (s_reload_qr_req.exchange(false)) {
        load_nvs_quick_reply();
    }
    if (s_reload_dict_req.exchange(false) && s_kbd_res_loaded) {
        reload_ctx_dict_on_ui();
    }

    s_last_thinking = thinking;
    {
        bool is_dirty = false;
        portENTER_CRITICAL(&s_pending_mux);
        is_dirty = (s_pending_reply_dirty && s_pending_reply && s_pending_reply[0]);
        portEXIT_CRITICAL(&s_pending_mux);
        if (is_dirty) {
            char *pending = get_pending_scratch();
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
            }
        } else if (muse_caption && muse_caption[0]) {
            history_update_latest_reply(muse_caption);
        }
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
        if (st == (uint8_t)HwNetStatus::CloudBusy) hdr_title = (g_w < 600) ? "辨識中" : "手寫(辨識中)";
        else if (st == (uint8_t)HwNetStatus::OfflineFallback) hdr_title = (g_w < 600) ? "手寫·離線" : "手寫(離線)";
        else hdr_title = "手寫";
    } else if (s_hist_mode) {
        hdr_title = "歷史";
    }
    if (hdr_title) {
        const int max_tw = std::max(40, (s_kbd.layer() == sticky_keyboard::Layer::Handwriting ? (g_w - 304) : (g_w - 224)) - 64);
        char fit_hdr[32];
        fit_utf8_text(FONT_M20, hdr_title, max_tw, fit_hdr, sizeof(fit_hdr));
        draw_text(58, (hdr_h - lh20) / 2, FONT_M20, fit_hdr, Color::Black);
    }

    const int btn_y = 6;
    const int btn_h = hdr_h - 12;

    /* Handwriting 1-2 Stroke InputMode Toggle Pill (自動 / 中文 / 英數) */
    if (s_kbd.layer() == sticky_keyboard::Layer::Handwriting) {
        auto hw_mode = sticky_handwriting::InputMode::Auto;
        if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            hw_mode = s_hw.inputMode();
            xSemaphoreGive(s_hw_mutex);
        }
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

    /* History Clock Icon (22x22) + Count (FONT_M20) — includes SD unlimited count */
    int hist_count_snap = hist_total_count_unlocked_sd();

    Rect hist_btn{(int16_t)(g_w - 224), (int16_t)btn_y, 72, (int16_t)btn_h};
    if (s_hist_mode) t->fill(hist_btn, black);
    const Paint h_fg = s_hist_mode ? white : black;
    const Color h_col = s_hist_mode ? Color::White : Color::Black;
    const int hcx = hist_btn.x + 22;
    t->stroke(Rect{(int16_t)(hcx - 11), (int16_t)(hcy - 11), 22, 22}, h_fg, 2, 11);
    t->fill(Rect{(int16_t)(hcx - 1), (int16_t)(hcy - 7), 2, 8}, h_fg);
    t->fill(Rect{(int16_t)(hcx - 1), (int16_t)hcy, 7, 2}, h_fg);
    char hist_lbl[16];
    snprintf(hist_lbl, sizeof(hist_lbl), "%d", hist_count_snap);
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
        static ChatTurn *s_draw_turn_snap = nullptr;
        if (!s_draw_turn_snap) {
            s_draw_turn_snap = static_cast<ChatTurn *>(muse_eink_util::psram_calloc(1, sizeof(ChatTurn)));
            if (!s_draw_turn_snap) s_draw_turn_snap = static_cast<ChatTurn *>(calloc(1, sizeof(ChatTurn)));
        }
        ChatTurn *turn_snap = s_draw_turn_snap;
        if (turn_snap) memset(turn_snap, 0, sizeof(ChatTurn));
        bool has_turn_snap = false;
        hist_lock();
        const int mem_cnt = s_hist_count;
        if (turn_snap && s_hist && mem_cnt > 0 && (!s_hist_mode || s_hist_view_idx < mem_cnt)) {
            const ChatTurn *at = history_get_turn(s_hist_mode ? s_hist_view_idx : 0);
            if (at) {
                *turn_snap = *at;
                has_turn_snap = true;
            }
        }
        hist_unlock();
        const uint32_t sd_cnt = sd_chat_idx_count();
        hist_count_snap = ((int)sd_cnt > mem_cnt) ? (int)sd_cnt : mem_cnt;
        if (s_hist_mode && !has_turn_snap && turn_snap && s_hist_view_idx >= 0 && (uint32_t)s_hist_view_idx < sd_cnt) {
            has_turn_snap = sd_chat_read_turn((uint32_t)s_hist_view_idx, turn_snap);
        }

        const char *shown_user = s_last_sent;
        const bool is_live_reply = (muse_caption && muse_caption[0] && !is_transient_caption(muse_caption));
        const char *shown_reply = nullptr;
        if (s_push_card_active && s_push_body_buf && s_push_body_buf[0]) {
            shown_user = s_push_title_buf[0] ? s_push_title_buf : "(文字推播)";
            shown_reply = s_push_body_buf;
        } else if (thinking) {
            shown_reply = is_live_reply ? muse_caption : "Muse 思考中...";
        } else if (s_last_captured_reply && s_last_captured_reply[0]) {
            shown_reply = s_last_captured_reply;
        } else if (is_live_reply) {
            shown_reply = muse_caption;
        } else {
            const bool is_ready = (!muse_state || !muse_state[0] || strcasecmp(muse_state, "READY") == 0 || strcasecmp(muse_state, "IDLE") == 0);
            shown_reply = is_ready ? "點下方指令、按麥克風或輸入提問" : muse_state;
        }
        if (s_hist_mode && has_turn_snap) {
            shown_user = turn_snap->user_text;
            shown_reply = turn_snap->reply_text[0] ? turn_snap->reply_text : "(等待回覆或無回覆紀錄)";
        }

        /* Reset page index when reply text changes */
        char sig_head[25];
        muse_eink_util::copy_utf8_safe(sig_head, sizeof(sig_head), shown_reply);
        char sig[48];
        snprintf(sig, sizeof(sig), "%d:%u:%s", s_hist_mode ? s_hist_view_idx : -1,
                 (unsigned)strlen(shown_reply), sig_head);
        if (strcmp(sig, s_paged_reply_sig) != 0) {
            snprintf(s_paged_reply_sig, sizeof(s_paged_reply_sig), "%s", sig);
            s_reply_page = 0;
            if (!thinking && shown_reply && shown_reply[0]) {
                avatar_trigger_speak_anim();
            }
        }

        /* v3.0.43 dual-mode decluttered layout: pure reading & focused input modes
         * replace the 72px mascot slot with a compact status dot + full-width text. */
        const bool avatar_happy = (s_avatar_happy_until_us > esp_timer_get_time());
        const bool avatar_disc = !muse_is_wifi_connected();
        const int cy = chat_y + 24;
        const int subbar_h = 28;
        const int meta_x = 12;

        /* Identify active turn metadata (source, timestamp, layout, title) */
        const ChatTurn *active_turn = has_turn_snap ? turn_snap : nullptr;
        const bool is_push_turn = active_turn && (active_turn->source == kSrcPushText || active_turn->source == kSrcPushImage);
        const uint8_t turn_layout = (active_turn && active_turn->source == kSrcPushText) ? active_turn->layout : 0;

        /* Compact top status strip: dot + status + source/timestamp/prompt */
        {
            const Rect dot{12, (int16_t)(chat_y + 6), 10, 10};
            if (avatar_disc || thinking || s_voice_active) {
                t->stroke(dot, black, 2, 5);
            } else {
                t->fill(dot, black, 5);
            }
            const char *st_lbl = avatar_disc ? "未連線"
                               : avatar_happy ? "開心"
                               : s_voice_active ? "聆聽中"
                               : thinking ? "思考中"
                               : (s_avatar_speak_active ? "回覆中" : (s_kbd_collapsed ? "閱讀" : "輸入"));
            draw_text(28, chat_y + 2, FONT_M16, st_lbl, Color::DarkGray);

            char ts_buf[32] = "";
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
                src_tag = (active_turn->flags & kFlagUrgent) ? "[急] " : "[推播] ";
            } else if (active_turn && active_turn->source == kSrcPushImage) {
                src_tag = "[推圖] ";
            }
            const char *lbl = (is_push_turn && active_turn->title[0]) ? active_turn->title : (shown_user ? shown_user : "");
            char lbl_fit[45];
            const size_t max_lbl = (s_hist_mode && g_w <= 520) ? 19u : sizeof(lbl_fit);
            muse_eink_util::copy_utf8_safe(lbl_fit, max_lbl, lbl);
            char uline[160];
            snprintf(uline, sizeof(uline), "%s%s%s", src_tag, ts_buf, lbl_fit);
            const int prompt_x = meta_x;
            draw_text(prompt_x, cy + 4, FONT_M16, uline, Color::Black);
        }

        /* Paginate reply using 22px Noto Sans CJK TC (FONT_M20) */
        int reply_y = cy + subbar_h + 4;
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
        const auto is_safe_img_path = [](const char *p) -> bool {
            if (!p || strncmp(p, "/storage/push_img/", 18) != 0) return false;
            const char *base = p + 18;
            if (!base[0] || base[0] == '.') return false;
            if (strchr(base, '/') != nullptr || strchr(base, '\\') != nullptr || strstr(base, "..") != nullptr) {
                return false;
            }
            return true;
        };
        const bool is_img_turn = active_turn && active_turn->source == kSrcPushImage &&
                                 is_safe_img_path(active_turn->image_path);
        const bool use_md = !is_img_turn && muse_eink_md::has_markdown_hint(shown_reply);
        static char *s_draw_page_buf = nullptr;
        if (!is_img_turn && !use_md && !s_draw_page_buf) {
            s_draw_page_buf = static_cast<char *>(muse_eink_util::psram_calloc(1, 2048));
            if (!s_draw_page_buf) s_draw_page_buf = static_cast<char *>(calloc(1, 2048));
        }
        char *page_buf = s_draw_page_buf;
        if (is_img_turn) {
            s_reply_total_pages = 1;
        } else if (use_md) {
            s_reply_total_pages = md_layout_and_draw(nullptr, shown_reply, reply_x, reply_y,
                                                     reply_w, avail_h, line_gap, s_reply_page, false);
        } else if (page_buf) {
            page_buf[0] = '\0';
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
        if (s_hist_mode && hist_count_snap > 1) {
            const int ow = std::max(52, text_width(FONT_M16, "較舊") + 16);
            Rect older_r{(int16_t)(rx - ow), (int16_t)cy, (int16_t)ow, (int16_t)subbar_h};
            t->stroke(older_r, black, 1);
            draw_text_centered(older_r.x + ow / 2, cy + 4, FONT_M16, "較舊", Color::Black);
            rx -= ow + 4;

            const int nw = std::max(52, text_width(FONT_M16, "較新") + 16);
            Rect newer_r{(int16_t)(rx - nw), (int16_t)cy, (int16_t)nw, (int16_t)subbar_h};
            t->stroke(newer_r, black, 1);
            draw_text_centered(newer_r.x + nw / 2, cy + 4, FONT_M16, "較新", Color::Black);
            rx -= nw + 4;

            const char *flbl = hist_filter_label(s_hist_filter);
            const int fw = std::max(48, text_width(FONT_M16, flbl) + 14);
            Rect flt_r{(int16_t)(rx - fw), (int16_t)cy, (int16_t)fw, (int16_t)subbar_h};
            if (s_hist_filter != 0) {
                t->fill(flt_r, black);
                draw_text_centered(flt_r.x + fw / 2, cy + 4, FONT_M16, flbl, Color::White);
            } else {
                t->stroke(flt_r, black, 1);
                draw_text_centered(flt_r.x + fw / 2, cy + 4, FONT_M16, flbl, Color::Black);
            }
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

        /* UX-2: Render cached .g4 push image directly in history; fall back to text if unreadable. */
        bool drew_img = false;
        if (is_img_turn) {
            drew_img = draw_chat_g4_scaled(t, active_turn->image_path, reply_x, reply_y, reply_w, avail_h);
        }
        if (!drew_img) {
            if (use_md) {
                md_layout_and_draw(t, shown_reply, reply_x, reply_y,
                                   reply_w, avail_h, line_gap, s_reply_page, true);
            } else if (page_buf) {
                draw_wrapped(reply_x, reply_y, reply_w, FONT_M20, page_buf, max_lines, line_gap, false, Color::Black);
            }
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
        sticky_keyboard::drawGboardKeyboard(ui, s_kbd, false, nullptr, nullptr, false, true, &s_pressed_rect);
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
    const int subbar_bot_sw = hdr_h_sw + 60;
    if (down && !is_move && y > subbar_bot_sw && y < reply_bot_sw) {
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
                if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                    sticky_keyboard::handleUnifiedTouch(s_kbd, s_active_group, s_cand_sx, y, g_w, g_h, &s_hw, true);
                    xSemaphoreGive(s_hw_mutex);
                }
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
                if (s_hw_mutex && xSemaphoreTake(s_hw_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                    sticky_keyboard::handleUnifiedTouch(s_kbd, s_active_group, s_exp_sx, y, g_w, g_h, &s_hw, true);
                    xSemaphoreGive(s_hw_mutex);
                }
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
        if (y >= hdr_h + 22 && y <= hdr_h + 62) {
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
            if (s_hist_mode) {
                const int hcnt = hist_total_count_unlocked_sd();
                if (hcnt > 1) {
                    const int ow = std::max(52, text_width(FONT_M16, "較舊") + 16);
                    if (x >= rx - ow - 2 && x <= rx) {
                        int nxt = hist_step_filtered(s_hist_view_idx, 1, hcnt, s_hist_filter);
                        if (nxt != s_hist_view_idx) { s_hist_view_idx = nxt; s_reply_page = 0; }
                        note_partial_refresh(false);
                        return true;
                    }
                    rx -= ow + 4;
                    const int nw = std::max(52, text_width(FONT_M16, "較新") + 16);
                    if (x >= rx - nw - 2 && x <= rx) {
                        int nxt = hist_step_filtered(s_hist_view_idx, -1, hcnt, s_hist_filter);
                        if (nxt != s_hist_view_idx) { s_hist_view_idx = nxt; s_reply_page = 0; }
                        note_partial_refresh(false);
                        return true;
                    }
                    rx -= nw + 4;
                    const char *flbl = hist_filter_label(s_hist_filter);
                    const int fw = std::max(48, text_width(FONT_M16, flbl) + 14);
                    if (x >= rx - fw - 2 && x <= rx) {
                        s_hist_filter = (uint8_t)((s_hist_filter + 1) % 3);
                        int snap = hist_step_filtered(-1, 1, hcnt, s_hist_filter);
                        if (snap >= 0 && snap < hcnt) s_hist_view_idx = snap;
                        s_reply_page = 0;
                        note_partial_refresh(false);
                        return true;
                    }
                    rx -= fw + 4;
                }
            }
            if (x < rx - 8 && (!s_kbd.text() || !s_kbd.text()[0])) {
                char copy_buf[256] = {};
                if (s_hist_mode) {
                    int ram_cnt = 0;
                    hist_lock();
                    ram_cnt = s_hist_count;
                    if (s_hist_view_idx >= 0 && s_hist_view_idx < ram_cnt) {
                        const ChatTurn *turn = history_get_turn(s_hist_view_idx);
                        if (turn) strlcpy(copy_buf, turn->user_text, sizeof(copy_buf));
                    }
                    hist_unlock();
                    if (!copy_buf[0] && s_hist_view_idx >= ram_cnt) {
                        ChatTurn *sd_tmp = static_cast<ChatTurn *>(muse_eink_util::psram_calloc(1, sizeof(ChatTurn)));
                        if (sd_tmp) {
                            if (sd_chat_read_turn((uint32_t)s_hist_view_idx, sd_tmp)) {
                                strlcpy(copy_buf, sd_tmp->user_text, sizeof(copy_buf));
                            }
                            heap_caps_free(sd_tmp);
                        }
                    }
                } else {
                    strlcpy(copy_buf, s_last_sent, sizeof(copy_buf));
                }
                if (copy_buf[0] && copy_buf[0] != '(') {
                    s_kbd.setText(copy_buf);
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

void taurus_chat_flush_dirty_now(void)
{
    if (!s_hist_dirty.load(std::memory_order_acquire)) return;
    hist_lock();
    if (s_hist_dirty.load(std::memory_order_acquire)) {
        history_save_disk();
    }
    hist_unlock();
}

void taurus_chat_flush_dirty_if_due(void)
{
    if (!s_hist_dirty.load(std::memory_order_acquire)) return;
    const int64_t now_us = esp_timer_get_time();
    const int64_t since = s_hist_dirty_since_us.load(std::memory_order_acquire);
    if (since > 0 && (now_us - since) >= kHistSaveDebounceUs) {
        taurus_chat_flush_dirty_now();
    }
}

bool taurus_chat_tick(void)
{
    taurus_chat_apply_ext_queue_on_ui();
    taurus_chat_flush_dirty_if_due();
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
    /* Pause periodic avatar refresh while keyboard is open so handwriting/Zhuyin stays responsive. */
    if (s_kbd_collapsed) {
        if (s_avatar_happy_until_us > 0 && now_us >= s_avatar_happy_until_us) {
            s_avatar_happy_until_us = 0;
            redraw = true;
        }
        if (s_last_thinking) {
            if (s_avatar_think_last_us == 0 || (now_us - s_avatar_think_last_us) >= 1600000LL) {
                s_avatar_think_last_us = now_us;
                s_avatar_think_frame ^= 1u;
                redraw = true;
                if (++s_avatar_partial_count >= 8) { s_avatar_partial_count = 0; s_partial_count = 0; }
            }
        }
        if (s_avatar_speak_active && (now_us - s_avatar_speak_last_us) >= 1100000LL) {
            s_avatar_speak_last_us = now_us;
            if (s_avatar_speak_step < 2) {
                ++s_avatar_speak_step;
            } else {
                s_avatar_speak_active = false;
                s_avatar_speak_step = 3;
            }
            redraw = true;
            if (++s_avatar_partial_count >= 8) { s_avatar_partial_count = 0; s_partial_count = 0; }
        }
    }
    if (s_reload_qr_req.load() || (s_reload_dict_req.load() && s_kbd_res_loaded)) {
        redraw = true;
    }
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
                start_cloud_handwriting(g.kw, g.gridH, s_hw.strokeGen());
                redraw = true;
            }
        }
        xSemaphoreGive(s_hw_mutex);
    }
    return redraw;
}


static void apply_ext_chat_msg_on_ui(bool is_user, const char *clean)
{
    if (!clean || !clean[0]) return;
    ensure_init();
    if (!s_hist) return;

    if (is_user) {
        if (s_last_sent[0] && strncmp(s_last_sent, clean, 64) == 0) return;
        bool dup = false;
        hist_lock();
        if (s_hist_count > 0) {
            int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
            dup = (strncmp(s_hist[latest].user_text, clean, 64) == 0);
        }
        hist_unlock();
        if (dup) return;
        char clean_fit[231];
        muse_eink_util::copy_utf8_safe(clean_fit, sizeof(clean_fit), clean);
        char label[256];
        snprintf(label, sizeof(label), "[網頁/手機] %s", clean_fit);
        history_push_user(label);
    } else {
        bool dup = false;
        bool has_reply = true;
        int cnt = 0;
        hist_lock();
        cnt = s_hist_count;
        if (cnt > 0) {
            int latest = (s_hist_head + kMaxHistoryTurns - 1) % kMaxHistoryTurns;
            dup = (strncmp(s_hist[latest].reply_text, clean, 96) == 0);
            has_reply = (s_hist[latest].reply_text[0] != '\0');
        }
        hist_unlock();
        if (has_reply && dup) return;
        if (has_reply && s_last_captured_reply && strncmp(s_last_captured_reply, clean, 96) == 0) return;
        if (cnt > 0 && !has_reply) {
            history_update_latest_reply(clean, nullptr, false);
        } else {
            history_update_latest_reply(clean, "[Muse 推播]", true);
        }
    }
    if (!s_open) {
        s_unread_ext_count.fetch_add(1);
    }
    request_draw();
}

static void on_ext_chat_msg(bool is_user, const char *msg_id, const char *text)
{
    (void)msg_id;
    if (!text || !text[0]) return;
    static constexpr size_t kCleanCap = 1024;
    char *clean = static_cast<char *>(muse_eink_util::psram_calloc(1, kCleanCap));
    bool clean_psram = (clean != nullptr);
    if (!clean) clean = static_cast<char *>(calloc(1, kCleanCap));
    if (!clean) return;
    muse_eink_util::copy_utf8_safe(clean, kCleanCap, text);
    if (char *att = strstr(clean, "\n[file:")) *att = '\0';
    bool skip = (!clean[0] || strcmp(clean, "[Voice note]") == 0);
    if (!skip) {
        ExtChatMsg *q = ensure_ext_q_buf();
        if (q) {
            portENTER_CRITICAL(&s_ext_q_mux);
            size_t next = (s_ext_q_head + 1u) % kExtQCap;
            if (next == s_ext_q_tail) {
                s_ext_q_tail = (s_ext_q_tail + 1u) % kExtQCap;
            }
            q[s_ext_q_head].is_user = is_user;
            muse_eink_util::copy_utf8_safe(q[s_ext_q_head].text, sizeof(q[s_ext_q_head].text), clean);
            s_ext_q_head = next;
            portEXIT_CRITICAL(&s_ext_q_mux);
            request_draw();
        }
    }
    if (clean_psram) heap_caps_free(clean);
    else free(clean);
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
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    muse_eink_util::copy_utf8_safe(muse_eink::s_pending_heard, sizeof(muse_eink::s_pending_heard), heard_text);
    muse_eink::s_pending_heard_dirty = true;
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    if (muse_eink::s_open_atomic.load()) muse_eink::request_draw();
}

extern "C" void muse_eink_taurus_notify_voice_stopped(void)
{
    muse_eink::s_voice_stop_req.store(true);
    if (muse_eink::s_open_atomic.load()) muse_eink::request_draw();
}

extern "C" void muse_eink_taurus_capture_reply(const char *reply)
{
    if (!reply || !reply[0] || muse_eink::is_transient_caption(reply)) return;
    bool changed = false;
    char *pb = muse_eink::ensure_pending_reply_buf();
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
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
    char *pb = muse_eink::ensure_pending_reply_buf();
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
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
    bool is_dirty = false;
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    is_dirty = (muse_eink::s_pending_reply_dirty && muse_eink::s_pending_reply && muse_eink::s_pending_reply[0]);
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    if (!is_dirty) return false;
    char *pending = muse_eink::get_pending_scratch();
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
    return auto_open;
}

extern "C" void muse_eink_taurus_clear_all_history(void)
{
    portENTER_CRITICAL(&muse_eink::s_pending_mux);
    if (muse_eink::s_pending_reply) muse_eink::s_pending_reply[0] = '\0';
    muse_eink::s_pending_reply_dirty = false;
    muse_eink::s_pending_heard[0] = '\0';
    muse_eink::s_pending_heard_dirty = false;
    muse_eink::s_push_ui_pending = false;
    portEXIT_CRITICAL(&muse_eink::s_pending_mux);
    muse_eink::s_voice_stop_req.store(false);
    muse_eink::s_unread_ext_count.store(0);
    if (__atomic_load_n(&muse_eink::s_ext_q, __ATOMIC_ACQUIRE) != nullptr) {
        portENTER_CRITICAL(&muse_eink::s_ext_q_mux);
        muse_eink::s_ext_q_head = 0;
        muse_eink::s_ext_q_tail = 0;
        portEXIT_CRITICAL(&muse_eink::s_ext_q_mux);
    }

    muse_eink::hist_lock();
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
        /* Erase both TCH7 Ping-Pong slot headers so Slot B cannot resurrect cleared history */
        esp_partition_erase_range(part, 0, 4096u);
        if (part->size >= muse_tch7::kSlotSize + 4096u) {
            esp_partition_erase_range(part, muse_tch7::kSlotSize, 4096u);
        }
    }
#endif
    muse_eink::s_tch7_gen = 0u;
    muse_eink::s_tch7_active_slot = -1;
    unlink(muse_eink::kSdChatIdx);
    unlink(muse_eink::kSdChatJsonl);
    muse_eink::sd_chat_idx_invalidate_cache();
    muse_eink::s_sd_last_hash = 0u;
    muse_eink::hist_unlock();
    ESP_LOGI(muse_eink::TAG, "Cleared all chat history from PSRAM and flash");
}

namespace muse_eink {

void taurus_chat_apply_ext_queue_on_ui(void)
{
    if (s_voice_stop_req.exchange(false)) {
        if (s_voice_active) {
            s_voice_active = false;
            request_draw();
        }
    }
    {
        char heard[256] = "";
        bool has_heard = false;
        bool has_push_ui = false;
        uint32_t push_dur_s = 0;
        portENTER_CRITICAL(&s_pending_mux);
        if (s_pending_heard_dirty) {
            muse_eink_util::copy_utf8_safe(heard, sizeof(heard), s_pending_heard);
            s_pending_heard_dirty = false;
            has_heard = true;
        }
        if (s_push_ui_pending) {
            has_push_ui = true;
            push_dur_s = s_push_ui_dur_s;
            s_push_ui_pending = false;
        }
        portEXIT_CRITICAL(&s_pending_mux);
        if (has_heard) {
            muse_eink_util::copy_utf8_safe(s_last_heard, sizeof(s_last_heard), heard);
            if (s_open) request_draw();
        }
        if (has_push_ui) {
            s_push_card_active = true;
            s_push_expire_us = (push_dur_s > 0)
                ? (esp_timer_get_time() + (int64_t)push_dur_s * 1000000LL)
                : 0;
            s_unread_ext_count.store(0);
            s_hist_mode = false;
            s_hist_view_idx = 0;
            s_reply_page = 0;
            request_draw();
        }
    }
    muse_eink_taurus_flush_pending();
    if (ExtChatMsg *q = __atomic_load_n(&s_ext_q, __ATOMIC_ACQUIRE)) {
        bool has_items = false;
        portENTER_CRITICAL(&s_ext_q_mux);
        has_items = (s_ext_q_tail != s_ext_q_head);
        portEXIT_CRITICAL(&s_ext_q_mux);
        if (has_items) {
            static ExtChatMsg *s_ext_msg_scratch = nullptr;
            if (!s_ext_msg_scratch) {
                s_ext_msg_scratch = static_cast<ExtChatMsg *>(muse_eink_util::psram_malloc(sizeof(ExtChatMsg)));
                if (!s_ext_msg_scratch) s_ext_msg_scratch = static_cast<ExtChatMsg *>(malloc(sizeof(ExtChatMsg)));
            }
            ExtChatMsg *msg = s_ext_msg_scratch;
            if (msg) {
                while (true) {
                    bool got = false;
                    portENTER_CRITICAL(&s_ext_q_mux);
                    if (s_ext_q_tail != s_ext_q_head) {
                        *msg = q[s_ext_q_tail];
                        s_ext_q_tail = (s_ext_q_tail + 1u) % kExtQCap;
                        got = true;
                    }
                    portEXIT_CRITICAL(&s_ext_q_mux);
                    if (!got) break;
                    apply_ext_chat_msg_on_ui(msg->is_user, msg->text);
                }
            }
        }
    }
}

bool taurus_chat_has_active_push(void)
{
    return s_open && s_push_card_active;
}

bool taurus_chat_handle_key(bool is_up)
{
    if (!s_open) return false;
    s_last_activity_us = esp_timer_get_time();
    int hcnt = 0;
    hist_lock();
    hcnt = s_hist_count;
    hist_unlock();
    const uint32_t sd_cnt = sd_chat_idx_count();
    if ((int)sd_cnt > hcnt) hcnt = (int)sd_cnt;
    if (is_up) {
        /* Up: previous page first, then OLDER history turn (++s_hist_view_idx) */
        if (s_reply_page > 0) {
            --s_reply_page;
        } else if (hcnt > 1) {
            if (!s_hist_mode) {
                s_hist_mode = true;
                s_hist_view_idx = 1;
            } else if (s_hist_view_idx + 1 < hcnt) {
                ++s_hist_view_idx;
            } else {
                return false;
            }
            s_reply_page = 0;
        } else if (!s_hist_mode && hcnt > 0) {
            s_hist_mode = true;
            s_hist_view_idx = 0;
            s_reply_page = 0;
        } else {
            return false;
        }
    } else {
        /* Down: next page first, then NEWER history turn (--s_hist_view_idx) */
        if (s_reply_page + 1 < s_reply_total_pages) {
            ++s_reply_page;
        } else if (s_hist_mode && s_hist_view_idx > 0) {
            --s_hist_view_idx;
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

/* Thread-safe pure-UTF-8 page estimate for RPC callers (avoids touching FreeInk font rasterizer off ui_task) */
static int estimate_text_pages(const char *text, int width_px, int max_lines)
{
    if (!text || !text[0] || width_px <= 0 || max_lines <= 0) return 1;
    int lines = 0;
    int line_px = 0;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(text);
    while (*p) {
        if (*p == '\r') { ++p; continue; }
        if (*p == '\n') {
            ++lines;
            line_px = 0;
            ++p;
            continue;
        }
        int adv = (*p < 0x80u) ? 11 : 22;
        size_t step = 1;
        if ((*p & 0xE0u) == 0xC0u) step = 2;
        else if ((*p & 0xF0u) == 0xE0u) step = 3;
        else if ((*p & 0xF8u) == 0xF0u) step = 4;
        for (size_t k = 1; k < step; ++k) {
            if (!p[k]) { step = k; break; }
        }
        p += step;
        if (line_px > 0 && line_px + adv > width_px) {
            ++lines;
            line_px = adv;
        } else {
            line_px += adv;
        }
    }
    if (line_px > 0 || lines == 0) ++lines;
    int pages = (lines + max_lines - 1) / max_lines;
    return pages > 0 ? pages : 1;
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

    char *clean_body = static_cast<char *>(muse_eink_util::psram_calloc(1, 2064));
    if (!clean_body) clean_body = static_cast<char *>(calloc(1, 2064));
    if (!clean_body) {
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
        resp->err_code = "invalid_params";
        resp->err_msg = "body empty after UTF-8 sanitize";
        return;
    }

    const int scr_w = (muse_eink::g_w > 0) ? muse_eink::g_w : 480;
    const int width_px = (req->layout == 2) ? (scr_w - 56) : (req->layout == 1 ? (scr_w - 40) : (scr_w - 24));
    const int max_lines = (req->layout == 2) ? 16 : (req->layout == 1 ? 20 : 22);
    int pages = estimate_text_pages(clean_body, width_px, max_lines);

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

    if (char *pb = muse_eink::ensure_push_body_buf()) {
        strlcpy(pb, clean_body, muse_eink::kReplyBufSz);
    }
    strlcpy(muse_eink::s_push_title_buf, turn.user_text, sizeof(muse_eink::s_push_title_buf));
    /* Keep push card isolated: do not pollute s_last_sent or overwrite chat last-reply cache. */
    muse_eink::sd_archive_latest_if_ready();
    muse_eink::history_save_disk();
    muse_eink::hist_unlock();

    sticky_dnd_cfg_t dnd{};
    sticky_dnd_get(&dnd);
    bool dnd_blocked = sticky_dnd_is_active() && !(req->urgent && dnd.urgent_bypass);
    float mode_t = 0;
    bool recording = (muse_state_mode(&mode_t) == MUSE_MODE_LISTENING);

    bool shown = false;
    if (!dnd_blocked && !recording) {
        portENTER_CRITICAL(&muse_eink::s_pending_mux);
        muse_eink::s_push_ui_dur_s = req->duration_s;
        muse_eink::s_push_ui_pending = true;
        portEXIT_CRITICAL(&muse_eink::s_pending_mux);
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

    char *body = static_cast<char *>(muse_eink_util::psram_malloc(2048));
    if (!body) body = static_cast<char *>(malloc(2048));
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
    if (cnt > 0) muse_eink::history_mark_dirty();
    muse_eink::hist_unlock();
    return cnt;
}

static bool is_safe_push_image_path(const char *p)
{
    if (!p || strncmp(p, "/storage/push_img/", 18) != 0) return false;
    const char *base = p + 18;
    if (!base[0] || base[0] == '.') return false;
    if (strchr(base, '/') != nullptr || strchr(base, '\\') != nullptr || strstr(base, "..") != nullptr) {
        return false;
    }
    return true;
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
            if (is_safe_push_image_path(t.image_path)) {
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
    if (muse_eink::s_hist_count > 0) {
        int vacated = (muse_eink::s_hist_head - muse_eink::s_hist_count + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
        memset(&muse_eink::s_hist[vacated], 0, sizeof(muse_eink::ChatTurn));
    }
    muse_eink::s_hist_count--;
    if (muse_eink::s_hist_count <= 0) {
        muse_eink::s_hist_count = 0;
        muse_eink::s_hist_mode = false;
        muse_eink::s_hist_view_idx = 0;
        muse_eink::s_unread_ext_count.store(0);
    } else {
        if (muse_eink::s_hist_view_idx >= muse_eink::s_hist_count) {
            muse_eink::s_hist_view_idx = muse_eink::s_hist_count - 1;
        }
        bool any_unread = false;
        for (int i = 0; i < muse_eink::s_hist_count; ++i) {
            int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            if (muse_eink::s_hist[idx].flags & muse_eink::kFlagUnread) {
                any_unread = true;
                break;
            }
        }
        if (!any_unread) muse_eink::s_unread_ext_count.store(0);
    }
    muse_eink::history_mark_dirty();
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
        muse_eink::ChatTurn *kept = static_cast<muse_eink::ChatTurn *>(
            muse_eink_util::psram_calloc(muse_eink::kMaxHistoryTurns, sizeof(muse_eink::ChatTurn)));
        bool kept_from_psram = (kept != nullptr);
        if (!kept) {
            kept = static_cast<muse_eink::ChatTurn *>(
                calloc(muse_eink::kMaxHistoryTurns, sizeof(muse_eink::ChatTurn)));
        }
        if (!kept) {
            ESP_LOGE(muse_eink::TAG, "history_clear: OOM allocating %uB scratch", (unsigned)hist_bytes);
            muse_eink::hist_unlock();
            return 0;
        }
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
        if (kept_from_psram) heap_caps_free(kept);
        else free(kept);
    }
    if (removed > 0) {
        if (muse_eink::s_hist_count <= 0) {
            muse_eink::s_hist_mode = false;
            muse_eink::s_hist_view_idx = 0;
            muse_eink::s_unread_ext_count.store(0);
        } else if (muse_eink::s_hist_view_idx >= muse_eink::s_hist_count) {
            muse_eink::s_hist_view_idx = muse_eink::s_hist_count - 1;
        }
        muse_eink::history_mark_dirty();
    }
    muse_eink::hist_unlock();
    if (!source_filter || !source_filter[0] || strcmp(source_filter, "push") == 0) {
        if (sticky_flash_assets::ensureMounted()) {
            DIR *dp = opendir("/storage/push_img");
            if (dp) {
                struct dirent *ent;
                while ((ent = readdir(dp)) != nullptr) {
                    if (ent->d_name[0] == '.') continue;
                    char fp[160];
                    snprintf(fp, sizeof(fp), "/storage/push_img/%.120s", ent->d_name);
                    remove(fp);
                }
                closedir(dp);
            }
        }
    }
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
    } else {
        sticky_flash_assets::ensureMounted();
    }
    char path[128];
    char tmp_path[136];
    char bak_path[136];
    snprintf(path, sizeof(path), "%s/history_export.%s", base, is_md ? "md" : "json");
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return false;

    size_t total_bytes = 0;
    bool io_ok = true;
    if (is_md) {
        muse_eink::ensure_init();
        muse_eink::ChatTurn *snap = nullptr;
        int snap_count = 0;
        muse_eink::hist_lock();
        const int n_turns = (muse_eink::s_hist && muse_eink::s_hist_count > 0)
                                ? (muse_eink::s_hist_count > muse_eink::kMaxHistoryTurns
                                       ? muse_eink::kMaxHistoryTurns
                                       : muse_eink::s_hist_count)
                                : 0;
        if (n_turns > 0) {
            snap = static_cast<muse_eink::ChatTurn *>(
                muse_eink_util::psram_malloc(static_cast<size_t>(n_turns) * sizeof(muse_eink::ChatTurn)));
            if (snap) {
                for (int i = 0; i < n_turns; ++i) {
                    int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
                    snap[i] = muse_eink::s_hist[idx];
                }
                snap_count = n_turns;
            } else {
                io_ok = false;
            }
        }
        muse_eink::hist_unlock();
        if (snap) {
            for (int i = 0; i < snap_count; ++i) {
                const muse_eink::ChatTurn &t = snap[i];
                int n = fprintf(fp, "## [%s] %s (ts=%lld)\n\n%s\n\n",
                                source_to_str(t.source),
                                t.title[0] ? t.title : t.user_text,
                                (long long)t.ts, t.reply_text);
                if (n < 0) { io_ok = false; break; }
                total_bytes += (size_t)n;
            }
            heap_caps_free(snap);
        }
    } else {
        muse_eink::ensure_init();
        cJSON *arr = cJSON_CreateArray();
        if (!arr) {
            io_ok = false;
        } else {
            muse_eink::hist_lock();
            for (int i = 0; i < muse_eink::s_hist_count; ++i) {
                int idx = (muse_eink::s_hist_head - 1 - i + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
                const muse_eink::ChatTurn &t = muse_eink::s_hist[idx];
                cJSON *item = cJSON_CreateObject();
                if (!item) continue;
                char seq_buf[16];
                snprintf(seq_buf, sizeof(seq_buf), "%u", (unsigned)t.seq_id);
                cJSON_AddStringToObject(item, "id", t.push_id[0] ? t.push_id : seq_buf);
                cJSON_AddNumberToObject(item, "ts", (double)t.ts);
                cJSON_AddStringToObject(item, "source", source_to_str(t.source));
                cJSON_AddStringToObject(item, "title", t.title[0] ? t.title : t.user_text);
                cJSON_AddStringToObject(item, "body", t.reply_text);
                cJSON_AddBoolToObject(item, "unread", (t.flags & muse_eink::kFlagUnread) != 0);
                cJSON_AddStringToObject(item, "priority", (t.flags & muse_eink::kFlagUrgent) ? "urgent" : "normal");
                if (t.image_path[0]) cJSON_AddStringToObject(item, "image_path", t.image_path);
                cJSON_AddItemToArray(arr, item);
            }
            muse_eink::hist_unlock();
            char *txt = cJSON_PrintUnformatted(arr);
            cJSON_Delete(arr);
            if (txt) {
                total_bytes = strlen(txt);
                if (total_bytes > 0 && fwrite(txt, 1, total_bytes, fp) != total_bytes) io_ok = false;
                cJSON_free(txt);
            } else {
                io_ok = false;
            }
        }
    }
    if (fflush(fp) != 0) io_ok = false;
    int fd = fileno(fp);
    if (io_ok && fd >= 0 && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) io_ok = false;
    if (fclose(fp) != 0) io_ok = false;
    if (!io_ok) {
        unlink(tmp_path);
        return false;
    }
    struct stat est{};
    bool had_orig = (stat(path, &est) == 0);
    if (had_orig) {
        unlink(bak_path);
        if (rename(path, bak_path) != 0) {
            unlink(tmp_path);
            return false;
        }
    }
    if (rename(tmp_path, path) != 0) {
        if (had_orig) rename(bak_path, path);
        unlink(tmp_path);
        return false;
    }
    if (had_orig) unlink(bak_path);
    if (out_path && path_cap > 0) strlcpy(out_path, path, path_cap);
    if (out_bytes) *out_bytes = total_bytes;
    return true;
}

extern "C" void muse_eink_taurus_reload_quick_reply(void)
{
    /* Defer mutation of UI quick-bar arrays to ui_task (avoids cross-thread race from RPC task) */
    muse_eink::s_reload_qr_req.store(true);
    if (muse_eink::taurus_chat_is_open()) {
        muse_eink::request_draw();
    }
}

extern "C" void muse_eink_taurus_reload_dict(void)
{
    /* Defer s_ctx_learner reload to ui_task (avoids cross-thread mutation while IME is active) */
    muse_eink::s_reload_dict_req.store(true);
    if (muse_eink::taurus_chat_is_open()) {
        muse_eink::request_draw();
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
        int64_t ts = (cJSON_IsNumber(ts_j) && std::isfinite(ts_j->valuedouble))
                         ? (int64_t)ts_j->valuedouble
                         : 0;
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
            int idx = (muse_eink::s_hist_head - 1 - k + muse_eink::kMaxHistoryTurns * 2) % muse_eink::kMaxHistoryTurns;
            const muse_eink::ChatTurn &ex = muse_eink::s_hist[idx];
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
        if (cJSON_IsString(img_j) && is_safe_push_image_path(img_j->valuestring)) {
            strlcpy(turn.image_path, img_j->valuestring, sizeof(turn.image_path));
        }
        if (cJSON_IsTrue(unr_j)) turn.flags |= muse_eink::kFlagUnread;
        if (cJSON_IsString(prio_j) && prio_j->valuestring && strcmp(prio_j->valuestring, "urgent") == 0) {
            turn.flags |= muse_eink::kFlagUrgent;
        }
        added++;
    }
    if (added > 0) muse_eink::history_mark_dirty();
    muse_eink::hist_unlock();
    if (out_skipped) *out_skipped = skipped;
    return added;
}
