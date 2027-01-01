/* Muse Native Quiz Tool (quiz.op v2) for Seeed reTerminal Sticky
 *
 * Actions:
 *   load   - Store compressed fixed-7-column CSV bank on SD (/sdcard/muse/quiz/<id>.csv)
 *   start  - Open native quiz UI (resumes saved progress if present)
 *   status - Small JSON progress snapshot
 *   result - Return compressed result string (persists until clear)
 *   clear  - Delete quiz/state/result (requires confirm=true)
 */
#include "muse_eink_quiz.h"
#include "taurus/sticky_flash_assets.h"
#include "taurus/sticky_toolbox_kbd.h"
#include "muse_eink_text.h"
#include "muse_sticky_push.h"

#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "muse_eink_util.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace muse_eink {
namespace {

static const char *TAG = "muse_quiz";
static constexpr const char *kSdRoot = "/sdcard";
static constexpr const char *kSdQuizDir = "/sdcard/muse/quiz";
static constexpr const char *kLfsQuizDir = "/storage/quiz";

static constexpr int kMaxQuestions = 20;
static constexpr int kMaxBanks = 24;
static constexpr int kMaxOpts = 4;
static constexpr int kMaxCsvBytes = 4096;
static constexpr int kMaxTextChars = 120;
static constexpr int kMaxOptChars = 20;
static constexpr int kMaxHintChars = 80;

static bool parse_strict_int(const char *s, int min_v, int max_v, int *out)
{
    if (!s || !s[0] || !out) return false;
    char *end = nullptr;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return false;
    if (v < min_v || v > max_v) return false;
    *out = (int)v;
    return true;
}
static constexpr int64_t kLongPressUs = 650000;
static constexpr int64_t kTouchCooldownUs = 600000;

struct QuizItem {
    char q[400];
    char opt[kMaxOpts][84];
    uint8_t opt_count;
    uint8_t ans;          // 0..3 (after shuffle mapping)
    char hint[256];
};

struct QuizResult {
    uint8_t ok;           // 0 or 1
    uint8_t tries;        // attempts made
    uint8_t hint_shown;   // 0 or 1
    uint16_t dur_s;       // seconds spent on this question
};

struct BankEntry {
    char id[28];
    char title[96];
    uint8_t count;
    uint8_t score;
    uint8_t done;
    uint8_t has_state;
};

enum class Phase : uint8_t {
    Empty = 0,
    List,
    Question,
    FeedbackOk,
    FeedbackHint,
    FeedbackReveal,
    Done,
};

static SemaphoreHandle_t s_mtx = nullptr;
static std::atomic<bool> s_open{false};
static std::atomic<bool> s_dirty{false};

static bool s_loaded = false;
static char s_id[28] = {};
static char s_title[96] = {};
static char s_who[48] = {};
static bool s_shuffle = false;
static int s_version = 1;
static int s_count = 0;
EXT_RAM_BSS_ATTR static QuizItem s_items[kMaxQuestions];
static QuizResult s_res[kMaxQuestions];

static int s_cur = 0;
static int s_stars = 0;
static int s_score = 0;
static bool s_done = false;
static bool s_q_graded = false;
static bool s_final_persisted = false;
static Phase s_phase = Phase::Empty;
static int s_last_picked = -1;
static int64_t s_start_us = 0;
static int s_dur_s = 0;
static int64_t s_q_start_us = 0;
static uint8_t s_order[kMaxQuestions] = {};
static int s_order_len = 0;
static bool s_review_mode = false;
static std::atomic<int> s_q_bottom_y{190};
EXT_RAM_BSS_ATTR static BankEntry s_banks[kMaxBanks];
static int s_bank_count = 0;
static int s_list_page = 0;
static int s_del_confirm_idx = -1;
static int64_t s_del_confirm_until_us = 0;

static bool s_press_down = false;
static bool s_press_moved = false;
static int16_t s_press_x = 0, s_press_y = 0;
static int64_t s_press_us = 0;
static int64_t s_last_action_us = 0;
static bool s_has_result_cache = false;
static portMUX_TYPE s_snap_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_snap_loaded = false;
static bool s_snap_done = false;
static bool s_snap_has_res = false;
static int s_snap_cur = 0;
static int s_snap_cnt = 0;
static int s_snap_stars = 0;
static char s_snap_id[28] = {};
static char s_snap_title[96] = {};

static void ensure_mtx(void)
{
    static portMUX_TYPE s_quiz_mux = portMUX_INITIALIZER_UNLOCKED;
    muse_eink_util::ensure_mutex(s_mtx, s_quiz_mux);
}

static bool sd_mounted(void)
{
    struct stat st{};
    return stat(kSdRoot, &st) == 0;
}

static bool ensure_dir(const char *path)
{
    struct stat st{};
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode);
    if (mkdir(path, 0775) == 0 || errno == EEXIST) {
        return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    }
    int saved_errno = errno;
    ESP_LOGE(TAG, "mkdir(%s) failed errno=%d (%s)", path, saved_errno, strerror(saved_errno));
    errno = saved_errno;
    return false;
}

/* NEW-P0-B: transparent SD primary + LittleFS (/storage/quiz) fallback when SD card is absent */
static const char *quiz_storage_dir(bool create_dirs = false)
{
    if (sd_mounted()) {
        if (!create_dirs || (ensure_dir("/sdcard/muse") && ensure_dir(kSdQuizDir))) {
            return kSdQuizDir;
        }
    }
    if (sticky_flash_assets::ensureMounted()) {
        if (!create_dirs || ensure_dir(kLfsQuizDir)) {
            return kLfsQuizDir;
        }
    }
    return nullptr;
}

static bool storage_available(void)
{
    return quiz_storage_dir(false) != nullptr;
}

static bool atomic_write_file(const char *path, const char *data, size_t len, int *out_errno = nullptr)
{
    if (!path || !path[0] || (len > 0 && !data)) {
        if (out_errno) *out_errno = EINVAL;
        return false;
    }
    char tmp_path[112];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        if (out_errno) *out_errno = ENAMETOOLONG;
        return false;
    }
    char bak_path[116];
    int bn = snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
    if (bn <= 0 || (size_t)bn >= sizeof(bak_path)) {
        if (out_errno) *out_errno = ENAMETOOLONG;
        return false;
    }
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        int e = errno;
        if (out_errno) *out_errno = e;
        ESP_LOGE(TAG, "fopen(%s) failed errno=%d (%s)", tmp_path, e, strerror(e));
        return false;
    }
    size_t w = (len > 0) ? fwrite(data, 1, len, fp) : 0;
    int fe = ferror(fp);
    int fl = fflush(fp);
    int sy = (fl == 0) ? fsync(fileno(fp)) : -1;
    int cl = fclose(fp);
    if (w != len || fe != 0 || fl != 0 || sy != 0 || cl != 0) {
        int e = errno;
        if (out_errno) *out_errno = e;
        ESP_LOGE(TAG, "write(%s) failed w=%u/%u fe=%d fl=%d sy=%d cl=%d errno=%d",
                 tmp_path, (unsigned)w, (unsigned)len, fe, fl, sy, cl, e);
        remove(tmp_path);
        return false;
    }
    remove(bak_path);
    const bool had_old = (rename(path, bak_path) == 0);
    if (rename(tmp_path, path) != 0) {
        int e = errno;
        if (out_errno) *out_errno = e;
        ESP_LOGE(TAG, "rename(%s -> %s) failed errno=%d (%s)", tmp_path, path, e, strerror(e));
        if (had_old) rename(bak_path, path);
        remove(tmp_path);
        return false;
    }
    if (had_old) remove(bak_path);
    if (out_errno) *out_errno = 0;
    return true;
}

static void reset_order(int n, bool shuffle_q)
{
    s_order_len = std::clamp(n, 0, kMaxQuestions);
    for (int i = 0; i < s_order_len; ++i) s_order[i] = (uint8_t)i;
    if (shuffle_q && s_order_len > 1) {
        for (int i = s_order_len - 1; i > 0; --i) {
            int j = (int)(esp_random() % (uint32_t)(i + 1));
            std::swap(s_order[i], s_order[j]);
        }
    }
    s_review_mode = false;
}

static int current_orig_idx(void)
{
    if (s_cur >= 0 && s_cur < s_order_len) return (int)s_order[s_cur];
    return std::clamp(s_cur, 0, std::max(0, s_count - 1));
}

static int build_wrong_order(void)
{
    int m = 0;
    for (int i = 0; i < s_count; ++i) {
        if (s_res[i].ok == 0) s_order[m++] = (uint8_t)i;
    }
    s_order_len = m;
    s_review_mode = (m > 0);
    return m;
}

static void accumulate_q_dur(int orig_idx)
{
    if (s_q_start_us <= 0 || orig_idx < 0 || orig_idx >= kMaxQuestions) return;
    int64_t elapsed_s = (esp_timer_get_time() - s_q_start_us) / 1000000LL;
    if (elapsed_s > 0) {
        int nd = (int)s_res[orig_idx].dur_s + (int)std::min<int64_t>(elapsed_s, 3600);
        s_res[orig_idx].dur_s = (uint16_t)std::min(nd, 65535);
    }
    s_q_start_us = 0;
}

static void make_path(char *out, size_t cap, const char *id, const char *ext);
static bool valid_id(const char *id);
static void copy_utf8_safe(char *dst, size_t cap, const char *src);
static void trim_crlf(char *line);
static int split_pipe(char *line, char *cols[], int max_cols);

static void append_hist_sd(void)
{
    const char *dir = quiz_storage_dir(true);
    if (!s_loaded || !dir) return;
    char path[96];
    snprintf(path, sizeof(path), "%s/%s.hist", dir, s_id);
    FILE *fp = fopen(path, "ab");
    if (!fp) return;
    int64_t ts = esp_timer_get_time() / 1000000LL;
    if (fprintf(fp, "%lld|%d|%d|%d|%d\n", (long long)ts, s_score, s_count, s_stars, s_dur_s) < 0) {
        ESP_LOGW(TAG, "append_hist_sd write failed: %s", path);
    }
    if (fflush(fp) == 0) {
        int fd = fileno(fp);
        if (fd >= 0 && fsync(fd) != 0) {
            ESP_LOGW(TAG, "append_hist_sd fsync failed: %s", path);
        }
    } else {
        ESP_LOGW(TAG, "append_hist_sd fflush failed: %s", path);
    }
    fclose(fp);
}

static void scan_banks_sd(void)
{
    s_bank_count = 0;
    const char *dir = quiz_storage_dir(false);
    if (!dir) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr && s_bank_count < kMaxBanks) {
        const char *nm = ent->d_name;
        size_t nl = strlen(nm);
        if (nl < 5 || strcmp(nm + nl - 4, ".csv") != 0) continue;
        char id[28] = {};
        size_t idl = nl - 4;
        if (idl == 0 || idl >= sizeof(id)) continue;
        memcpy(id, nm, idl);
        id[idl] = '\0';
        if (!valid_id(id)) continue;

        BankEntry &be = s_banks[s_bank_count];
        memset(&be, 0, sizeof(be));
        copy_utf8_safe(be.id, sizeof(be.id), id);
        copy_utf8_safe(be.title, sizeof(be.title), id);

        char path[96];
        make_path(path, sizeof(path), id, "csv");
        FILE *fp = fopen(path, "rb");
        if (fp) {
            char hdr[192] = {};
            if (fgets(hdr, sizeof(hdr), fp)) {
                trim_crlf(hdr);
                char *hp = hdr;
                if ((unsigned char)hp[0] == 0xEF && (unsigned char)hp[1] == 0xBB && (unsigned char)hp[2] == 0xBF) hp += 3;
                char *cols[4] = {};
                if (split_pipe(hp, cols, 4) >= 3) {
                    copy_utf8_safe(be.title, sizeof(be.title), cols[1][0] ? cols[1] : id);
                    int bc = 0;
                    if (parse_strict_int(cols[2], 0, kMaxQuestions, &bc)) be.count = (uint8_t)bc;
                }
            }
            fclose(fp);
        }

        make_path(path, sizeof(path), id, "state");
        FILE *sfp = fopen(path, "rb");
        if (sfp) {
            char sline[64] = {};
            if (fgets(sline, sizeof(sline), sfp)) {
                int cur = 0, sc = 0, st = 0, dn = 0, dur = 0;
                if (sscanf(sline, "%d|%d|%d|%d|%d", &cur, &sc, &st, &dn, &dur) == 5) {
                    be.has_state = 1;
                    be.score = (uint8_t)std::clamp(sc, 0, kMaxQuestions);
                    be.done = (uint8_t)(dn ? 1 : 0);
                }
            }
            fclose(sfp);
        }
        s_bank_count++;
    }
    closedir(d);
    if (s_bank_count >= 1) {
        std::sort(s_banks, s_banks + s_bank_count, [](const BankEntry &a, const BankEntry &b) {
            return strcmp(a.id, b.id) < 0;
        });
    }
}

static void sync_status_snapshot(void)
{
    portENTER_CRITICAL(&s_snap_mux);
    s_snap_loaded = s_loaded;
    s_snap_done = s_done;
    s_snap_has_res = s_has_result_cache;
    s_snap_cur = s_cur;
    s_snap_cnt = s_count;
    s_snap_stars = s_stars;
    memcpy(s_snap_id, s_id, sizeof(s_snap_id));
    memcpy(s_snap_title, s_title, sizeof(s_snap_title));
    portEXIT_CRITICAL(&s_snap_mux);
}

static bool valid_id(const char *id)
{
    if (!id || !id[0]) return false;
    size_t n = strlen(id);
    if (n > 24) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = id[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static size_t utf8_char_count(const char *s)
{
    size_t count = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        if ((*p & 0xC0) != 0x80) count++;
        p++;
    }
    return count;
}

static void copy_utf8_safe(char *dst, size_t cap, const char *src)
{
    muse_eink_util::copy_utf8_safe(dst, cap, src);
}

static void trim_crlf(char *line)
{
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) {
        line[--n] = '\0';
    }
}

static int split_pipe(char *line, char *cols[], int max_cols)
{
    if (!line || !cols || max_cols <= 0) return 0;
    int n = 0;
    char *p = line;
    cols[n++] = p;
    while (*p && n < max_cols) {
        if (*p == '|') {
            *p = '\0';
            cols[n++] = p + 1;
        }
        p++;
    }
    return n;
}

static void make_path(char *out, size_t cap, const char *id, const char *ext)
{
    const char *dir = quiz_storage_dir(false);
    snprintf(out, cap, "%s/%s.%s", dir ? dir : kLfsQuizDir, id, ext);
}

static bool save_active_id(const char *id)
{
    const char *dir = quiz_storage_dir(true);
    if (!dir) return false;
    char apath[96];
    snprintf(apath, sizeof(apath), "%s/active_id.txt", dir);
    return atomic_write_file(apath, id, strlen(id));
}

static bool load_active_id(char *out, size_t cap)
{
    out[0] = '\0';
    const char *dir = quiz_storage_dir(false);
    if (!dir) return false;
    char apath[96];
    snprintf(apath, sizeof(apath), "%s/active_id.txt", dir);
    FILE *fp = fopen(apath, "rb");
    if (!fp) return false;
    size_t r = fread(out, 1, cap - 1, fp);
    fclose(fp);
    out[r] = '\0';
    trim_crlf(out);
    return valid_id(out);
}

static void shuffle_item_options(QuizItem &it)
{
    if (it.opt_count < 2) return;
    // Fisher-Yates across non-empty compact options
    uint8_t order[kMaxOpts] = {0, 1, 2, 3};
    int n = it.opt_count;
    for (int i = n - 1; i > 0; --i) {
        int j = (int)(esp_random() % (uint32_t)(i + 1));
        std::swap(order[i], order[j]);
    }
    char tmp_opt[kMaxOpts][84] = {};
    uint8_t new_ans = 0;
    for (int i = 0; i < n; ++i) {
        copy_utf8_safe(tmp_opt[i], sizeof(tmp_opt[i]), it.opt[order[i]]);
        if (order[i] == it.ans) new_ans = (uint8_t)i;
    }
    for (int i = 0; i < n; ++i) {
        copy_utf8_safe(it.opt[i], sizeof(it.opt[i]), tmp_opt[i]);
    }
    it.ans = new_ans;
}

static bool save_csv_sd(const char *id, const char *raw, size_t raw_len, int *out_errno = nullptr)
{
    const char *dir = quiz_storage_dir(true);
    if (!dir) {
        if (out_errno) *out_errno = errno ? errno : ENODEV;
        return false;
    }
    char path[96];
    snprintf(path, sizeof(path), "%s/%s.csv", dir, id);
    return atomic_write_file(path, raw, raw_len, out_errno);
}

static bool parse_quiz_csv(const char *raw, size_t raw_len, const char *forced_id,
                           const char **err_code, const char **err_msg,
                           bool save_raw_to_sd = false)
{
    if (!raw || raw_len == 0) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "data required";
        return false;
    }
    if (raw_len > (size_t)kMaxCsvBytes) {
        if (err_code) *err_code = "too_large";
        if (err_msg) *err_msg = "quiz CSV exceeds 4096 bytes";
        return false;
    }

    char *buf = (char *)malloc(raw_len + 1);
    if (!buf) {
        if (err_code) *err_code = "out_of_memory";
        if (err_msg) *err_msg = "oom";
        return false;
    }
    memcpy(buf, raw, raw_len);
    buf[raw_len] = '\0';

    char *parse_start = buf;
    if (raw_len >= 3 && (unsigned char)parse_start[0] == 0xEF &&
        (unsigned char)parse_start[1] == 0xBB && (unsigned char)parse_start[2] == 0xBF) {
        parse_start += 3;
    }

    char *ctx = nullptr;
    char *line = strtok_r(parse_start, "\n", &ctx);
    while (line) {
        trim_crlf(line);
        if (line[0]) break;
        line = strtok_r(nullptr, "\n", &ctx);
    }
    if (!line) {
        free(buf);
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "missing header line";
        return false;
    }

    char *hcols[8] = {};
    int hn = split_pipe(line, hcols, 8);
    if (hn < 3) {
        free(buf);
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "header must be id|title|n[|v=1|s=1|who=...]";
        return false;
    }

    const char *id_src = (forced_id && forced_id[0]) ? forced_id : hcols[0];
    if (!valid_id(id_src)) {
        free(buf);
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "invalid quiz id ([A-Za-z0-9_-], max 24)";
        return false;
    }

    int declared_n = 0;
    if (!parse_strict_int(hcols[2], 1, kMaxQuestions, &declared_n)) {
        free(buf);
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "question count must be 1..20";
        return false;
    }

    int ver = 1;
    bool shuf = false;
    char who[48] = {};
    for (int i = 3; i < hn; ++i) {
        if (strncmp(hcols[i], "v=", 2) == 0) {
            if (!parse_strict_int(hcols[i] + 2, 1, 2, &ver)) {
                free(buf);
                if (err_code) *err_code = "unsupported_version";
                if (err_msg) *err_msg = "only v=1..2 supported";
                return false;
            }
        } else if (strncmp(hcols[i], "s=", 2) == 0) {
            int sv = 0;
            if (!parse_strict_int(hcols[i] + 2, 0, 1, &sv)) {
                free(buf);
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "s= must be 0 or 1";
                return false;
            }
            shuf = (sv != 0);
        } else if (strncmp(hcols[i], "who=", 4) == 0) {
            copy_utf8_safe(who, sizeof(who), hcols[i] + 4);
        }
    }

    EXT_RAM_BSS_ATTR static QuizItem tmp_items[kMaxQuestions];
    memset(tmp_items, 0, sizeof(tmp_items));
    int qcnt = 0;

    while ((line = strtok_r(nullptr, "\n", &ctx)) != nullptr) {
        trim_crlf(line);
        if (!line[0]) continue;
        if (qcnt >= kMaxQuestions) {
            free(buf);
            if (err_code) *err_code = "too_large";
            if (err_msg) *err_msg = "exceeds max 20 questions";
            return false;
        }
        char *cols[8] = {};
        int cn = split_pipe(line, cols, 8);
        if (cn < 6) {
            free(buf);
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "row must be t|o1|o2|o3|o4|a|h";
            return false;
        }
        if (utf8_char_count(cols[0]) == 0 || utf8_char_count(cols[0]) > kMaxTextChars) {
            free(buf);
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "question text must be 1..120 chars";
            return false;
        }
        QuizItem &it = tmp_items[qcnt];
        copy_utf8_safe(it.q, sizeof(it.q), cols[0]);

        int raw_ans = -1;
        if (!parse_strict_int(cols[5], 0, kMaxOpts - 1, &raw_ans)) {
            free(buf);
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "answer index must be 0..3";
            return false;
        }
        int mapped_ans = -1;
        int oc = 0;
        for (int k = 0; k < kMaxOpts; ++k) {
            const char *ov = cols[1 + k];
            if (ov && ov[0]) {
                if (utf8_char_count(ov) > kMaxOptChars) {
                    free(buf);
                    if (err_code) *err_code = "invalid_param";
                    if (err_msg) *err_msg = "option text exceeds 20 chars";
                    return false;
                }
                if (k == raw_ans) mapped_ans = oc;
                copy_utf8_safe(it.opt[oc++], sizeof(it.opt[0]), ov);
            }
        }
        if (oc < 2 || mapped_ans < 0 || mapped_ans >= oc) {
            free(buf);
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "row needs 2..4 options and valid answer index";
            return false;
        }
        it.opt_count = (uint8_t)oc;
        it.ans = (uint8_t)mapped_ans;
        if (cn >= 7 && cols[6] && cols[6][0]) {
            if (utf8_char_count(cols[6]) > kMaxHintChars) {
                free(buf);
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "hint text exceeds 80 chars";
                return false;
            }
            copy_utf8_safe(it.hint, sizeof(it.hint), cols[6]);
        }
        if (shuf) shuffle_item_options(it);
        qcnt++;
    }

    if (qcnt == 0 || qcnt != declared_n) {
        free(buf);
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = (qcnt == 0) ? "quiz has no questions" : "question count mismatch";
        return false;
    }

    char parsed_id[sizeof(s_id)] = {};
    copy_utf8_safe(parsed_id, sizeof(parsed_id), id_src);

    if (save_raw_to_sd) {
        int io_err = 0;
        if (!save_csv_sd(parsed_id, raw, raw_len, &io_err)) {
            free(buf);
            static char io_msg[96];
            snprintf(io_msg, sizeof(io_msg), "failed writing quiz CSV to SD (errno=%d)", io_err);
            if (err_code) *err_code = "io_error";
            if (err_msg) *err_msg = io_msg;
            return false;
        }
    }

    const char *title_src = hcols[1];
    if ((unsigned char)title_src[0] == 0xEF && (unsigned char)title_src[1] == 0xBB &&
        (unsigned char)title_src[2] == 0xBF) {
        title_src += 3;
    }
    copy_utf8_safe(s_id, sizeof(s_id), parsed_id);
    copy_utf8_safe(s_title, sizeof(s_title), title_src);
    free(buf);
    ESP_LOGI(TAG, "parsed title='%s' first_bytes=%02x %02x %02x %02x",
             s_title,
             (unsigned char)s_title[0], (unsigned char)s_title[1],
             (unsigned char)s_title[2], (unsigned char)s_title[3]);
    copy_utf8_safe(s_who, sizeof(s_who), who);
    s_version = ver;
    s_shuffle = shuf;
    s_count = qcnt;
    memcpy(s_items, tmp_items, sizeof(s_items));
    memset(s_res, 0, sizeof(s_res));
    s_cur = 0;
    s_stars = 0;
    s_score = 0;
    s_done = false;
    s_final_persisted = false;
    s_phase = Phase::Question;
    s_last_picked = -1;
    reset_order(qcnt, shuf);
    s_start_us = esp_timer_get_time();
    s_q_start_us = s_start_us;
    s_dur_s = 0;
    s_loaded = true;
    return true;
}

static bool load_csv_sd(const char *id)
{
    if (!storage_available() || !valid_id(id)) return false;
    char path[96];
    make_path(path, sizeof(path), id, "csv");
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    char *buf = (char *)malloc(kMaxCsvBytes + 1);
    if (!buf) { fclose(fp); return false; }
    size_t r = fread(buf, 1, kMaxCsvBytes, fp);
    fclose(fp);
    buf[r] = '\0';
    bool ok = parse_quiz_csv(buf, r, id, nullptr, nullptr, false);
    free(buf);
    return ok;
}

static void save_state_sd(void)
{
    const char *dir = quiz_storage_dir(true);
    if (!s_loaded || !dir) return;
    char buf[512];
    auto append_fmt = [&](size_t &p, int w) -> bool {
        if (w < 0) return false;
        if (p + (size_t)w >= sizeof(buf)) {
            p = sizeof(buf) - 1;
            return false;
        }
        p += (size_t)w;
        return true;
    };
    size_t pos = 0;
    const int olen = (s_order_len > 0) ? s_order_len : s_count;
    const int save_cur = s_q_graded ? std::min(s_count, s_cur + 1) : s_cur;
    const bool save_done = s_done || (s_q_graded && save_cur >= olen);
    bool ok = append_fmt(pos, snprintf(buf, sizeof(buf), "%d|%d|%d|%d|%d\n",
                                       save_cur, s_score, s_stars, save_done ? 1 : 0, s_dur_s));
    for (int i = 0; i < s_count && ok && pos + 1 < sizeof(buf); ++i) {
        ok = append_fmt(pos, snprintf(buf + pos, sizeof(buf) - pos, "%d|%d|%d|%u\n",
                                      s_res[i].ok, s_res[i].tries, s_res[i].hint_shown, (unsigned)s_res[i].dur_s));
    }
    if (s_order_len > 0 && s_order_len <= s_count && ok && pos + 8 < sizeof(buf)) {
        ok = append_fmt(pos, snprintf(buf + pos, sizeof(buf) - pos, "O|%d|", s_order_len));
        for (int i = 0; i < s_order_len && ok && pos + 4 < sizeof(buf); ++i) {
            ok = append_fmt(pos, snprintf(buf + pos, sizeof(buf) - pos, "%s%u", i ? "," : "", (unsigned)s_order[i]));
        }
        if (ok && pos + 2 < sizeof(buf)) {
            append_fmt(pos, snprintf(buf + pos, sizeof(buf) - pos, "\n"));
        }
    }
    if (pos > 0) {
        char path[96];
        snprintf(path, sizeof(path), "%s/%s.state", dir, s_id);
        atomic_write_file(path, buf, pos);
    }
    sync_status_snapshot();
}

static void load_state_sd(const char *id)
{
    if (!s_loaded || !storage_available()) return;
    char path[96];
    make_path(path, sizeof(path), id, "state");
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    char line[64];
    if (fgets(line, sizeof(line), fp)) {
        int cur = 0, sc = 0, st = 0, dn = 0, dur = 0;
        if (sscanf(line, "%d|%d|%d|%d|%d", &cur, &sc, &st, &dn, &dur) == 5) {
            s_cur = std::clamp(cur, 0, s_count);
            s_score = std::clamp(sc, 0, s_count);
            s_stars = std::clamp(st, 0, s_count);
            s_done = (dn != 0);
            s_q_graded = false;
            s_final_persisted = s_done;
            s_dur_s = std::max(0, dur);
            s_phase = s_done ? Phase::Done : Phase::Question;
        }
    }
    for (int i = 0; i < s_count && fgets(line, sizeof(line), fp); ++i) {
        int ok = 0, tr = 0, hi = 0, qdur = 0;
        int matched = sscanf(line, "%d|%d|%d|%d", &ok, &tr, &hi, &qdur);
        if (matched >= 3) {
            s_res[i].ok = (uint8_t)(ok ? 1 : 0);
            s_res[i].tries = (uint8_t)std::clamp(tr, 0, 99);
            s_res[i].hint_shown = (uint8_t)(hi ? 1 : 0);
            s_res[i].dur_s = (uint16_t)std::clamp(qdur, 0, 65535);
        }
    }
    char oline[128];
    if (fgets(oline, sizeof(oline), fp) && oline[0] == 'O' && oline[1] == '|') {
        char *p = oline + 2;
        char *sep = strchr(p, '|');
        if (sep) {
            *sep = '\0';
            int olen = 0;
            if (parse_strict_int(p, 1, kMaxQuestions, &olen) && olen == s_count) {
                uint8_t tmp[kMaxQuestions] = {};
                bool seen[kMaxQuestions] = {};
                int got = 0;
                char *tok = sep + 1;
                while (got < olen && tok && *tok) {
                    char *endp = nullptr;
                    long v = strtol(tok, &endp, 10);
                    if (endp == tok || v < 0 || v >= s_count || seen[v]) break;
                    tmp[got++] = (uint8_t)v;
                    seen[v] = true;
                    if (*endp == ',') tok = endp + 1;
                    else break;
                }
                if (got == olen) {
                    memcpy(s_order, tmp, (size_t)olen);
                    s_order_len = olen;
                }
            }
        }
    }
    fclose(fp);
}

static int format_result_buf(char *buf, size_t cap)
{
    if (!buf || cap == 0 || !s_loaded) return 0;
    size_t pos = 0;
    auto append_fmt = [&](int w) -> bool {
        if (w < 0) return false;
        if (pos + (size_t)w >= cap) {
            pos = cap - 1;
            return false;
        }
        pos += (size_t)w;
        return true;
    };
    bool ok = false;
    if (s_who[0]) {
        ok = append_fmt(snprintf(buf, cap, "%s|%d|%d|%d|%d|who=%s\n", s_id, s_score, s_count, s_stars, s_dur_s, s_who));
    } else {
        ok = append_fmt(snprintf(buf, cap, "%s|%d|%d|%d|%d\n", s_id, s_score, s_count, s_stars, s_dur_s));
    }
    for (int i = 0; i < s_count && ok && pos + 1 < cap; ++i) {
        ok = append_fmt(snprintf(buf + pos, cap - pos, "%d|%d|%d|%d|%u\n",
                                 i, s_res[i].ok, s_res[i].tries, s_res[i].hint_shown, (unsigned)s_res[i].dur_s));
    }
    buf[pos] = '\0';
    return (int)pos;
}

static bool save_result_sd(void)
{
    if (!s_loaded) return false;
    s_has_result_cache = true;
    sync_status_snapshot();
    const char *dir = quiz_storage_dir(true);
    if (!dir) return false;
    char buf[1024];
    int len = format_result_buf(buf, sizeof(buf));
    if (len <= 0 || (size_t)len >= sizeof(buf)) return false;
    char path[96];
    int pn = snprintf(path, sizeof(path), "%s/%s.res", dir, s_id);
    if (pn <= 0 || (size_t)pn >= sizeof(path)) return false;
    return atomic_write_file(path, buf, (size_t)len);
}

static bool has_result_sd(const char *id)
{
    if (!storage_available() || !valid_id(id)) return false;
    char path[96];
    make_path(path, sizeof(path), id, "res");
    struct stat st{};
    return stat(path, &st) == 0 && st.st_size > 0;
}

static bool read_result_sd(const char *id, char *out, size_t cap)
{
    out[0] = '\0';
    if (!storage_available() || !valid_id(id)) return false;
    char path[96];
    make_path(path, sizeof(path), id, "res");
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    size_t r = fread(out, 1, cap - 1, fp);
    fclose(fp);
    out[r] = '\0';
    return r > 0;
}

static void delete_quiz_files(const char *id)
{
    const char *dir = quiz_storage_dir(false);
    if (!dir || !valid_id(id)) return;
    char path[96];
    make_path(path, sizeof(path), id, "csv"); remove(path);
    make_path(path, sizeof(path), id, "state"); remove(path);
    make_path(path, sizeof(path), id, "res"); remove(path);
    make_path(path, sizeof(path), id, "hist"); remove(path);
    char active_id[28] = {};
    if (load_active_id(active_id, sizeof(active_id)) && strcmp(active_id, id) == 0) {
        char apath[96];
        snprintf(apath, sizeof(apath), "%s/active_id.txt", dir);
        remove(apath);
    }
}

static void draw_vec_star(freeink::ui::DisplayTarget *t, int cx, int cy, int r, bool filled)
{
    Paint ink = Paint::solid(Color::Black);
    // Simple symmetric 8-point / 5-point crisp star geometry using lines & core fill
    const float kPi = 3.14159265f;
    freeink::ui::Point pts[10];
    for (int i = 0; i < 10; ++i) {
        float ang = -kPi / 2.0f + (float)i * (kPi / 5.0f);
        float rad = (i % 2 == 0) ? (float)r : (float)r * 0.45f;
        pts[i].x = (int16_t)(cx + (int)lroundf(cosf(ang) * rad));
        pts[i].y = (int16_t)(cy + (int)lroundf(sinf(ang) * rad));
    }
    if (filled) {
        // Scanline polygon fill for crisp solid 5-point star (no square artifact)
        for (int py = cy - r; py <= cy + r; ++py) {
            int xs[10];
            int nx = 0;
            for (int i = 0; i < 10; ++i) {
                int j = (i + 1) % 10;
                int y0 = pts[i].y, y1 = pts[j].y;
                if ((y0 <= py && y1 > py) || (y1 <= py && y0 > py)) {
                    int x0 = pts[i].x, x1 = pts[j].x;
                    xs[nx++] = x0 + (int)((float)(py - y0) * (float)(x1 - x0) / (float)(y1 - y0));
                }
            }
            for (int a = 0; a < nx - 1; ++a) {
                for (int b = a + 1; b < nx; ++b) {
                    if (xs[b] < xs[a]) std::swap(xs[a], xs[b]);
                }
            }
            for (int a = 0; a + 1 < nx; a += 2) {
                int w = xs[a + 1] - xs[a] + 1;
                if (w > 0) t->fill(Rect{(int16_t)xs[a], (int16_t)py, (int16_t)w, 1}, ink);
            }
        }
    } else {
        for (int i = 0; i < 10; ++i) {
            t->line(pts[i], pts[(i + 1) % 10], 2, ink);
        }
    }
}

static void restart_quiz(void)
{
    if (!s_loaded) return;
    if (s_shuffle) {
        for (int i = 0; i < s_count; ++i) shuffle_item_options(s_items[i]);
    }
    memset(s_res, 0, sizeof(s_res));
    s_cur = 0;
    s_score = 0;
    s_stars = 0;
    s_done = false;
    s_final_persisted = false;
    reset_order(s_count, s_shuffle);
    s_phase = Phase::Question;
    s_last_picked = -1;
    s_start_us = esp_timer_get_time();
    s_q_start_us = s_start_us;
    s_dur_s = 0;
    save_state_sd();
}

struct QuizListLayout {
    int per_page;
    int total_pages;
    int row_h;
    int gap;
    int top_y;
    int footer_h;
};

static QuizListLayout compute_quiz_list_layout(int bcnt, int W, int H)
{
    const bool land = (W > H);
    QuizListLayout L{};
    L.per_page = land ? 3 : 5;
    L.total_pages = std::max(1, (bcnt + L.per_page - 1) / L.per_page);
    L.footer_h = 56;
    L.gap = land ? 12 : 14;
    L.top_y = 62 + (land ? 12 : 18);
    const int n_on_page = std::clamp(bcnt, 1, L.per_page);
    const int avail = std::max(100, H - L.top_y - L.footer_h - 8);
    const int min_h = land ? 88 : 100;
    const int max_h = land ? 136 : 156;
    L.row_h = std::clamp((avail - L.gap * (n_on_page - 1)) / n_on_page, min_h, max_h);
    return L;
}

static Rect quiz_list_row_rect(int local_idx, const QuizListLayout &L, int W)
{
    int y = L.top_y + local_idx * (L.row_h + L.gap);
    return Rect{22, (int16_t)y, (int16_t)(W - 44), (int16_t)L.row_h};
}

static Rect opt_rect(int idx, int n, int W, int H)
{
    const bool land = (W > H);
    const int margin = 22;
    const int bot = H - 70;
    if (land && n >= 3) {
        const int top = std::clamp(s_q_bottom_y + 16, 146, 244);
        const int avail = std::max(132, bot - top);
        const int col_gap = 16;
        const int row_gap = 12;
        const int bw = (W - margin * 2 - col_gap) / 2;
        const int bh = std::clamp((avail - row_gap) / 2, 54, 96);
        int col = idx % 2;
        int row = idx / 2;
        return Rect{(int16_t)(margin + col * (bw + col_gap)),
                    (int16_t)(top + row * (bh + row_gap)),
                    (int16_t)bw, (int16_t)bh};
    }
    const int top = std::clamp(s_q_bottom_y + 18, land ? 146 : 186, land ? 248 : 356);
    const int avail = std::max(160, bot - top);
    const int gap = land ? 12 : 14;
    const int rows = std::max(2, n);
    const int bh = std::min(land ? 84 : 108, (avail - gap * (rows - 1)) / rows);
    return Rect{(int16_t)margin, (int16_t)(top + idx * (bh + gap)),
                (int16_t)(W - margin * 2), (int16_t)bh};
}

}  // namespace

void quiz_open(void)
{
    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    scan_banks_sd();
    s_list_page = 0;
    s_del_confirm_idx = -1;
    s_del_confirm_until_us = 0;
    if (!s_loaded) {
        char id[28] = {};
        if (load_active_id(id, sizeof(id)) && load_csv_sd(id)) {
            load_state_sd(id);
            s_has_result_cache = has_result_sd(id);
            sync_status_snapshot();
        }
    }
    if (s_bank_count >= 1) {
        s_phase = Phase::List;
    } else if (!s_loaded && s_bank_count == 1) {
        if (load_csv_sd(s_banks[0].id)) {
            load_state_sd(s_banks[0].id);
            save_active_id(s_banks[0].id);
            s_has_result_cache = has_result_sd(s_banks[0].id);
            sync_status_snapshot();
        }
    }
    if (s_loaded && s_phase == Phase::Question && s_q_start_us == 0) {
        s_q_start_us = esp_timer_get_time();
    }
    s_press_down = false;
    s_open.store(true);
    s_dirty.store(false);
    xSemaphoreGive(s_mtx);
    navigation_changed();
    request_draw();
}

void quiz_close(void)
{
    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_loaded && !s_done && s_start_us > 0) {
        accumulate_q_dur(current_orig_idx());
        s_dur_s += (int)std::max<int64_t>(0, (esp_timer_get_time() - s_start_us) / 1000000LL);
        s_start_us = 0;
        save_state_sd();
    }
    s_open.store(false);
    xSemaphoreGive(s_mtx);
    navigation_changed();
    request_draw();
}

bool quiz_is_open(void)
{
    return s_open.load();
}

void quiz_screen(Screen &screen)
{
    (void)screen;
    auto *t = target();
    const int W = g_w, H = g_h;
    Paint ink = Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, white);

    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool loaded = s_loaded;
    int cur = s_cur;
    int cnt = s_count;
    int stars = s_stars;
    int score = s_score;
    Phase phase = s_phase;
    int last_pick = s_last_picked;
    int olen = s_order_len > 0 ? s_order_len : cnt;
    bool review = s_review_mode;
    int orig_i = (cur >= 0 && cur < s_order_len) ? (int)s_order[cur] : cur;
    char title[96];
    copy_utf8_safe(title, sizeof(title),
                   (phase == Phase::List) ? "今日小挑戰" :
                   review ? "錯題再挑戰" :
                   (s_title[0] ? s_title : "小挑戰"));
    QuizItem item{};
    if (loaded && orig_i >= 0 && orig_i < cnt) item = s_items[orig_i];
    int bcnt = s_bank_count;
    const int64_t now_us = esp_timer_get_time();
    if (s_del_confirm_idx >= 0 && (now_us > s_del_confirm_until_us || s_del_confirm_idx >= bcnt)) {
        s_del_confirm_idx = -1;
        s_del_confirm_until_us = 0;
    }
    int del_idx = s_del_confirm_idx;
    const QuizListLayout list_layout = compute_quiz_list_layout(bcnt, W, H);
    if (s_list_page < 0) s_list_page = 0;
    if (s_list_page >= list_layout.total_pages) s_list_page = list_layout.total_pages - 1;
    int list_page = s_list_page;
    const int page_start = list_page * list_layout.per_page;
    BankEntry page_snap[5] = {};
    int page_snap_cnt = 0;
    char del_id_snap[28] = {};
    if (phase == Phase::List && bcnt > 0) {
        for (int li = 0; li < list_layout.per_page && li < 5 && (page_start + li) < bcnt; ++li) {
            page_snap[page_snap_cnt++] = s_banks[page_start + li];
        }
        if (del_idx >= 0 && del_idx < bcnt) {
            copy_utf8_safe(del_id_snap, sizeof(del_id_snap), s_banks[del_idx].id);
        }
    }
    xSemaphoreGive(s_mtx);

    /* Header */
    constexpr int kHeaderH = 62;
    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    draw_text_centered_sized(W / 2, 16, 26, title);
    if (loaded && phase != Phase::List) {
        char st_txt[16];
        snprintf(st_txt, sizeof(st_txt), "%d", stars);
        int sw = text_width_sized(24, st_txt);
        draw_text_sized(W - 18 - sw, 18, 24, st_txt);
        draw_vec_star(t, W - 36 - sw, kHeaderH / 2, 10, true);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    if (phase == Phase::List) {
        if (bcnt == 0) {
            draw_text_centered_sized(W / 2, H / 2 - 28, 30, "還沒有挑戰包喔");
            draw_text_centered_sized(W / 2, H / 2 + 22, 20, "可以請 Muse 幫你準備小挑戰！");
            return;
        }
        const bool land = (W > H);
        const uint16_t title_px = land ? 26 : 30;
        const int start_idx = page_start;
        for (int local_i = 0; local_i < page_snap_cnt; ++local_i) {
            int i = start_idx + local_i;
            Rect r = quiz_list_row_rect(local_i, list_layout, W);
            t->fill(r, Paint::solid(Color::LightGray), 10);
            t->stroke(r, ink, (i == del_idx) ? 3 : 2, 10);
            const char *act_lbl = page_snap[local_i].done ? "再挑戰" : (page_snap[local_i].has_state ? "繼續" : "開始");
            const int pill_w = 88;
            const int pill_h = 38;
            const int pill_x = r.x + r.width - pill_w - 16;
            const int pill_y = r.y + (r.height - pill_h) / 2;
            t->fill(Rect{(int16_t)pill_x, (int16_t)pill_y, (int16_t)pill_w, (int16_t)pill_h}, ink, 8);
            draw_text_centered_sized(pill_x + pill_w / 2, pill_y + 8, 20, act_lbl, Color::White);

            const int ty = (r.height >= 116) ? (r.y + 20) : (r.y + 12);
            const int sy = (r.height >= 116) ? (r.y + r.height - 42) : (r.y + r.height - 32);
            char fitted_title[96];
            fit_utf8_sized(title_px, page_snap[local_i].title, std::max(80, r.width - pill_w - 52),
                           fitted_title, sizeof(fitted_title));
            draw_text_sized(r.x + 20, ty, title_px, fitted_title);
            char sub[64];
            if (page_snap[local_i].done) {
                snprintf(sub, sizeof(sub), "%d 題  |  上次 %d / %d",
                         page_snap[local_i].count, page_snap[local_i].score, page_snap[local_i].count);
            } else if (page_snap[local_i].has_state) {
                snprintf(sub, sizeof(sub), "%d 題  |  進行中，點一下繼續", page_snap[local_i].count);
            } else {
                snprintf(sub, sizeof(sub), "%d 題  |  新挑戰", page_snap[local_i].count);
            }
            draw_text_sized(r.x + 20, sy, 20, sub);
        }

        const int fy = H - list_layout.footer_h;
        t->fill(Rect{0, (int16_t)fy, (int16_t)W, 1}, ink);
        if (del_idx >= 0 && del_idx < bcnt && del_id_snap[0]) {
            const int bw = (W - 44) / 2;
            Rect cbtn{16, (int16_t)(fy + 8), (int16_t)bw, (int16_t)(list_layout.footer_h - 16)};
            Rect dbtn{(int16_t)(28 + bw), (int16_t)(fy + 8), (int16_t)bw, (int16_t)(list_layout.footer_h - 16)};
            t->stroke(cbtn, ink, 2, 8);
            draw_text_centered_sized(cbtn.x + cbtn.width / 2, cbtn.y + 8, 19, "取消刪除");
            t->fill(dbtn, ink, 8);
            char dlbl[48];
            snprintf(dlbl, sizeof(dlbl), "確認刪除 %s", del_id_snap);
            char dlbl_fit[48];
            fit_utf8_sized(18, dlbl, dbtn.width - 12, dlbl_fit, sizeof(dlbl_fit));
            draw_text_centered_sized(dbtn.x + dbtn.width / 2, dbtn.y + 9, 18, dlbl_fit, Color::White);
        } else if (list_layout.total_pages > 1) {
            if (list_page > 0) {
                draw_text_sized(20, fy + 16, 20, "< 上頁");
            } else {
                draw_text_sized(20, fy + 16, 20, "< 上頁", Color::DarkGray);
            }
            char pbuf[48];
            snprintf(pbuf, sizeof(pbuf), "第 %d / %d 頁（%d 份）",
                     list_page + 1, list_layout.total_pages, bcnt);
            draw_text_centered_sized(W / 2, fy + 17, 18, pbuf);
            const char *nxt_lbl = "下頁 >";
            int nw = text_width_sized(20, nxt_lbl);
            if (list_page + 1 < list_layout.total_pages) {
                draw_text_sized(W - 20 - nw, fy + 16, 20, nxt_lbl);
            } else {
                draw_text_sized(W - 20 - nw, fy + 16, 20, nxt_lbl, Color::DarkGray);
            }
        } else {
            draw_text_centered_sized(W / 2, fy + 17, 18, "點選挑戰包開始  |  長按卡片刪除");
        }
        return;
    }

    if (!loaded || cnt == 0) {
        draw_text_centered_sized(W / 2, H / 2 - 28, 30, "還沒有挑戰包喔");
        draw_text_centered_sized(W / 2, H / 2 + 22, 20, "可以請 Muse 幫你準備小挑戰！");
        return;
    }

    if (phase == Phase::Done) {
        const int cy = kHeaderH + (H - kHeaderH) / 2;
        const int star_show = std::clamp(cnt, 0, kMaxQuestions);
        if (star_show <= 10) {
            const int sr = (star_show <= 5) ? 20 : 13;
            const int gap = sr * 2 + 12;
            const int start_x = W / 2 - ((star_show - 1) * gap) / 2;
            for (int i = 0; i < star_show; ++i) {
                draw_vec_star(t, start_x + i * gap, cy - 128, sr, i < stars);
            }
        } else {
            const int row0 = (star_show + 1) / 2;
            const int row1 = star_show - row0;
            const int sr = 11;
            const int gap = sr * 2 + 10;
            const int sx0 = W / 2 - ((row0 - 1) * gap) / 2;
            const int sx1 = W / 2 - ((row1 - 1) * gap) / 2;
            for (int i = 0; i < row0; ++i) {
                draw_vec_star(t, sx0 + i * gap, cy - 146, sr, i < stars);
            }
            for (int i = 0; i < row1; ++i) {
                draw_vec_star(t, sx1 + i * gap, cy - 112, sr, (row0 + i) < stars);
            }
        }
        char sline[48];
        snprintf(sline, sizeof(sline), "%d / %d", score, cnt);
        draw_text_centered_sized(W / 2, cy - 72, 38, sline);
        char star_line[48];
        snprintf(star_line, sizeof(star_line), "獲得 %d 顆星星", stars);
        draw_text_centered_sized(W / 2, cy - 12, 28, star_line);
        const char *enc = review ? "錯題複習完成，進步很多！" :
                          (score == cnt) ? "太厲害了！全部闖關成功！" :
                          (score * 2 >= cnt) ? "表現很棒，離滿分只差一點！" : "練習一下，下次一定更強！";
        draw_text_centered_sized(W / 2, cy + 40, 26, enc);

        const int by = H - 88;
        const bool has_wrong = (!review && score < cnt);
        if (has_wrong) {
            const int bw = (W - 56) / 3;
            Rect b0{16, (int16_t)(by + 4), (int16_t)bw, 70};
            Rect b1{(int16_t)(28 + bw), (int16_t)(by + 4), (int16_t)bw, 70};
            Rect b2{(int16_t)(40 + bw * 2), (int16_t)(by + 4), (int16_t)bw, 70};
            t->fill(b0, Paint::solid(Color::White)); t->stroke(b0, ink, 3, 10);
            t->stroke(b1, ink, 2, 10);
            t->stroke(b2, ink, 2, 10);
            draw_text_centered_sized(b0.x + b0.width / 2, b0.y + 22, 24, "重做錯題");
            draw_text_centered_sized(b1.x + b1.width / 2, b1.y + 22, 24, "再玩一次");
            draw_text_centered_sized(b2.x + b2.width / 2, b2.y + 22, 24, "離開");
        } else {
            const int bw = (W - 44) / 2;
            Rect b0{16, (int16_t)(by + 4), (int16_t)bw, 70};
            Rect b1{(int16_t)(28 + bw), (int16_t)(by + 4), (int16_t)bw, 70};
            t->fill(b0, Paint::solid(Color::LightGray)); t->stroke(b0, ink, 2, 10);
            t->stroke(b1, ink, 2, 10);
            draw_text_centered_sized(b0.x + b0.width / 2, b0.y + 22, 24, "再玩一次");
            draw_text_centered_sized(b1.x + b1.width / 2, b1.y + 22, 24, "離開");
        }
        return;
    }

    /* Clean progress strip + bar (avoids CJK/ASCII baseline drift) */
    char prog[40];
    snprintf(prog, sizeof(prog), "%d / %d", cur + 1, olen);
    draw_text_sized(22, kHeaderH + 6, 24, prog);
    const int bar_x = 104, bar_y = kHeaderH + 17, bar_w = W - 126, bar_h = 10;
    t->fill(Rect{(int16_t)bar_x, (int16_t)bar_y, (int16_t)bar_w, (int16_t)bar_h}, Paint::solid(Color::LightGray));
    const int fill_w = (olen > 0) ? (bar_w * (cur + 1)) / olen : 0;
    if (fill_w > 0) {
        t->fill(Rect{(int16_t)bar_x, (int16_t)bar_y, (int16_t)fill_w, (int16_t)bar_h}, ink);
    }

    /* Question body: adaptive FreeType font sizing so max-length questions never truncate */
    const bool land = (W > H);
    const int q_x = 22;
    const int q_y = kHeaderH + 44;
    const int q_w = W - 44;
    const int max_q_h = land ? 140 : 210;
    struct QFontTier { uint16_t px; int lh; int max_lines; };
    static constexpr QFontTier kQTiersPort[4] = {{34, 42, 4}, {28, 35, 5}, {24, 30, 6}, {20, 26, 8}};
    static constexpr QFontTier kQTiersLand[4] = {{30, 38, 3}, {26, 33, 4}, {22, 28, 5}, {18, 24, 6}};
    const QFontTier *tiers = land ? kQTiersLand : kQTiersPort;
    int chosen_q = 3;
    for (int ti = 0; ti < 4; ++ti) {
        int need = count_wrapped_sized(q_w, tiers[ti].px, item.q);
        if (need <= tiers[ti].max_lines && need * tiers[ti].lh <= max_q_h) {
            chosen_q = ti;
            break;
        }
    }
    s_q_bottom_y = draw_wrapped_sized(q_x, q_y, q_w, tiers[chosen_q].lh,
                                      tiers[chosen_q].max_lines, tiers[chosen_q].px, item.q);

    /* Option buttons with adaptive single-line / 2-line wrapping (zero edge overflow) */
    for (int i = 0; i < item.opt_count; ++i) {
        Rect r = opt_rect(i, item.opt_count, W, H);
        bool highlight = (phase == Phase::FeedbackOk && i == last_pick) ||
                         (phase == Phase::FeedbackReveal && i == (int)item.ans);
        char lbl[120];
        snprintf(lbl, sizeof(lbl), "%d.  %s", i + 1, item.opt[i]);
        Color fg = highlight ? Color::White : Color::Black;
        if (highlight) {
            t->fill(r, ink, 10);
        } else {
            t->fill(r, Paint::solid(Color::LightGray), 10);
            t->stroke(r, ink, 2, 10);
        }
        const int inner_w = std::max(40, r.width - 32);
        uint16_t single_px = 0;
        static constexpr uint16_t kSingleTries[3] = {26, 22, 18};
        for (uint16_t try_px : kSingleTries) {
            if (text_width_sized(try_px, lbl) <= inner_w) {
                single_px = try_px;
                break;
            }
        }
        if (single_px > 0) {
            int lh = line_height_sized(single_px);
            draw_text_sized(r.x + 16, r.y + (r.height - lh) / 2, single_px, lbl, fg);
        } else {
            uint16_t wpx = 16;
            int wlines = 2;
            static constexpr uint16_t kWrapTries[3] = {22, 18, 16};
            for (uint16_t try_px : kWrapTries) {
                int nl = count_wrapped_sized(inner_w, try_px, lbl);
                if (nl <= 2) { wpx = try_px; wlines = std::max(1, nl); break; }
            }
            int wlh = std::max((int)wpx + 4, line_height_sized(wpx));
            if (wlines * wlh > r.height - 8) {
                wlh = std::max(18, (r.height - 8) / std::max(1, wlines));
            }
            int sy = r.y + std::max(4, (r.height - wlines * wlh) / 2);
            draw_wrapped_sized(r.x + 16, sy, inner_w, wlh, 2, wpx, lbl, fg);
        }
    }

    /* Footer feedback / hint bar */
    const int fy = H - 62;
    t->fill(Rect{0, (int16_t)fy, (int16_t)W, 1}, ink);
    if (phase == Phase::FeedbackOk) {
        draw_text_centered_sized(W / 2, fy + 16, 20, "答對了！點一下繼續下一題");
    } else if (phase == Phase::FeedbackHint) {
        char hbuf[280];
        if (item.hint[0]) snprintf(hbuf, sizeof(hbuf), "提示：%s", item.hint);
        else snprintf(hbuf, sizeof(hbuf), "再想一下，再試一次！");
        uint16_t hpx = (text_width_sized(18, hbuf) <= W - 36) ? 18 : 16;
        if (count_wrapped_sized(W - 36, hpx, hbuf) <= 1) {
            draw_text_centered_sized(W / 2, fy + 17, hpx, hbuf);
        } else {
            draw_wrapped_sized(18, fy + 8, W - 36, 22, 2, 16, hbuf);
        }
    } else if (phase == Phase::FeedbackReveal) {
        char rbuf[160];
        snprintf(rbuf, sizeof(rbuf), "答案是 %d. %s（點一下繼續）", item.ans + 1, item.opt[item.ans]);
        if (text_width_sized(20, rbuf) <= W - 32) {
            draw_text_centered_sized(W / 2, fy + 16, 20, rbuf);
        } else if (text_width_sized(16, rbuf) <= W - 32) {
            draw_text_centered_sized(W / 2, fy + 18, 16, rbuf);
        } else {
            draw_wrapped_sized(18, fy + 8, W - 36, 22, 2, 16, rbuf);
        }
    } else {
        draw_text_centered_sized(W / 2, fy + 16, 20, "點選答案  |  返回可暫離續做");
    }
}

bool quiz_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (down && !is_move) {
        s_press_down = true;
        s_press_moved = false;
        s_press_x = x;
        s_press_y = y;
        s_press_us = now_us;
        return true;
    }
    if (is_move) {
        if (s_press_down && (abs(x - s_press_x) > 24 || abs(y - s_press_y) > 24)) {
            s_press_moved = true;
        }
        return true;
    }
    if (down || !s_press_down) return true;
    s_press_down = false;

    const int W = g_w, H = g_h;
    const int dx = x - s_press_x;
    const int dy = y - s_press_y;
    const bool moved = s_press_moved || (abs(dx) > 24 || abs(dy) > 24);
    s_press_moved = false;
    if (moved) {
        ensure_mtx();
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_phase == Phase::List && s_bank_count > 0) {
            QuizListLayout L = compute_quiz_list_layout(s_bank_count, W, H);
            if (L.total_pages > 1 && abs(dx) >= 60 && abs(dx) > abs(dy)) {
                s_del_confirm_idx = -1;
                s_del_confirm_until_us = 0;
                int nxt = s_list_page + (dx < 0 ? 1 : -1);
                if (nxt >= 0 && nxt < L.total_pages && nxt != s_list_page) {
                    s_list_page = nxt;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                }
            }
        }
        xSemaphoreGive(s_mtx);
        return true;
    }

    const bool is_long = (now_us - s_press_us >= kLongPressUs);
    if (!is_long && s_last_action_us > 0 && (now_us - s_last_action_us) < kTouchCooldownUs) {
        return true;
    }
    constexpr int kHeaderH = 62;

    if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
        ensure_mtx();
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_phase != Phase::List && !is_long) {
            if (s_loaded && !s_done && s_start_us > 0) {
                accumulate_q_dur(current_orig_idx());
                s_dur_s += (int)std::max<int64_t>(0, (esp_timer_get_time() - s_start_us) / 1000000LL);
                s_start_us = 0;
                save_state_sd();
            }
            scan_banks_sd();
            if (s_bank_count >= 1) {
                s_phase = Phase::List;
                s_del_confirm_idx = -1;
                s_del_confirm_until_us = 0;
                s_last_action_us = now_us;
                xSemaphoreGive(s_mtx);
                request_draw();
                return true;
            }
        }
        xSemaphoreGive(s_mtx);
        quiz_close();
        return true;
    }

    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_phase == Phase::List) {
        QuizListLayout L = compute_quiz_list_layout(s_bank_count, W, H);
        if (s_list_page < 0) s_list_page = 0;
        if (s_list_page >= L.total_pages) s_list_page = L.total_pages - 1;
        const int fy = H - L.footer_h;

        if (s_del_confirm_idx >= 0) {
            const bool active_del = (now_us <= s_del_confirm_until_us && s_del_confirm_idx < s_bank_count);
            if (active_del && y >= fy && x >= W / 2) {
                char del_id[28];
                copy_utf8_safe(del_id, sizeof(del_id), s_banks[s_del_confirm_idx].id);
                delete_quiz_files(del_id);
                if (s_loaded && strcmp(s_id, del_id) == 0) {
                    s_loaded = false;
                    s_id[0] = '\0';
                    s_count = 0;
                    s_done = false;
                    s_q_graded = false;
                    s_final_persisted = false;
                    s_has_result_cache = false;
                }
                scan_banks_sd();
                QuizListLayout L2 = compute_quiz_list_layout(s_bank_count, W, H);
                if (s_list_page >= L2.total_pages) s_list_page = L2.total_pages - 1;
                sync_status_snapshot();
            }
            s_del_confirm_idx = -1;
            s_del_confirm_until_us = 0;
            s_last_action_us = now_us;
            xSemaphoreGive(s_mtx);
            request_draw();
            return true;
        }

        if (y >= fy) {
            if (L.total_pages > 1) {
                if (x < W / 3 && s_list_page > 0) {
                    s_list_page--;
                    s_last_action_us = now_us;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                } else if (x > (W * 2) / 3 && s_list_page + 1 < L.total_pages) {
                    s_list_page++;
                    s_last_action_us = now_us;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                }
            }
            xSemaphoreGive(s_mtx);
            return true;
        }

        const int start_idx = s_list_page * L.per_page;
        for (int local_i = 0; local_i < L.per_page; ++local_i) {
            int i = start_idx + local_i;
            if (i >= s_bank_count) break;
            Rect r = quiz_list_row_rect(local_i, L, W);
            if (x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height) {
                if (is_long) {
                    s_del_confirm_idx = i;
                    s_del_confirm_until_us = now_us + 5000000LL;
                    s_last_action_us = now_us;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                }
                char pick_id[28];
                copy_utf8_safe(pick_id, sizeof(pick_id), s_banks[i].id);
                if (load_csv_sd(pick_id)) {
                    load_state_sd(pick_id);
                    save_active_id(pick_id);
                    s_has_result_cache = has_result_sd(pick_id);
                    if (!s_done) {
                        s_start_us = esp_timer_get_time();
                        s_q_start_us = s_start_us;
                    }
                    sync_status_snapshot();
                }
                s_last_action_us = now_us;
                xSemaphoreGive(s_mtx);
                request_draw();
                return true;
            }
        }
        xSemaphoreGive(s_mtx);
        return true;
    }

    if (!s_loaded || s_count == 0) {
        xSemaphoreGive(s_mtx);
        return true;
    }

    if (s_phase == Phase::Done) {
        if (y >= H - 88) {
            const bool has_wrong = (!s_review_mode && s_score < s_count);
            if (has_wrong) {
                if (x < W / 3) {
                    if (build_wrong_order() > 0) {
                        s_cur = 0;
                        s_last_picked = -1;
                        s_phase = Phase::Question;
                        s_q_start_us = esp_timer_get_time();
                    }
                    s_last_action_us = now_us;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                } else if (x < W * 2 / 3) {
                    restart_quiz();
                    s_last_action_us = now_us;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                    return true;
                } else {
                    xSemaphoreGive(s_mtx);
                    quiz_close();
                    return true;
                }
            } else if (x < W / 2) {
                restart_quiz();
                s_last_action_us = now_us;
                xSemaphoreGive(s_mtx);
                request_draw();
                return true;
            } else {
                xSemaphoreGive(s_mtx);
                quiz_close();
                return true;
            }
        }
        xSemaphoreGive(s_mtx);
        return true;
    }

    if (s_phase == Phase::FeedbackOk || s_phase == Phase::FeedbackReveal) {
        s_cur++;
        s_q_graded = false;
        s_last_picked = -1;
        int olen = s_order_len > 0 ? s_order_len : s_count;
        if (s_cur >= olen) {
            if (s_review_mode) {
                s_review_mode = false;
                s_phase = Phase::Done;
            } else {
                s_done = true;
                s_phase = Phase::Done;
                if (s_start_us > 0) {
                    s_dur_s += (int)std::max<int64_t>(0, (esp_timer_get_time() - s_start_us) / 1000000LL);
                    s_start_us = 0;
                }
                if (!s_final_persisted) {
                    save_state_sd();
                    save_result_sd();
                    append_hist_sd();
                    s_final_persisted = true;
                }
            }
        } else {
            s_phase = Phase::Question;
            s_q_start_us = esp_timer_get_time();
            if (!s_review_mode) save_state_sd();
        }
        s_last_action_us = now_us;
        xSemaphoreGive(s_mtx);
        request_draw();
        return true;
    }

    int orig_idx = current_orig_idx();
    QuizItem &it = s_items[orig_idx];
    QuizResult &qr = s_res[orig_idx];
    int picked = -1;
    for (int i = 0; i < it.opt_count; ++i) {
        Rect r = opt_rect(i, it.opt_count, W, H);
        if (x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height) {
            picked = i;
            break;
        }
    }
    if (picked < 0) {
        xSemaphoreGive(s_mtx);
        return true;
    }

    s_last_picked = picked;
    if (!s_review_mode) qr.tries++;
    bool correct = (picked == (int)it.ans);
    if (correct) {
        accumulate_q_dur(orig_idx);
        if (!s_review_mode) {
            qr.ok = 1;
            s_score++;
            s_stars++;
            s_q_graded = true;
        }
        s_phase = Phase::FeedbackOk;
        sticky_buzzer_tone(1046, 120, 65, false);
    } else if (qr.tries == 1 && !s_review_mode) {
        qr.hint_shown = 1;
        s_phase = Phase::FeedbackHint;
        sticky_buzzer_tone(330, 140, 55, false);
    } else {
        accumulate_q_dur(orig_idx);
        if (!s_review_mode) {
            qr.ok = 0;
            s_q_graded = true;
        }
        s_phase = Phase::FeedbackReveal;
        sticky_buzzer_tone(240, 180, 55, false);
    }
    s_last_action_us = now_us;
    if (!s_review_mode) {
        const int olen = (s_order_len > 0) ? s_order_len : s_count;
        if (s_q_graded && olen > 0 && (s_cur + 1) >= olen && !s_final_persisted) {
            if (s_start_us > 0) {
                s_dur_s += (int)std::max<int64_t>(0, (esp_timer_get_time() - s_start_us) / 1000000LL);
                s_start_us = 0;
            }
            save_state_sd();
            save_result_sd();
            append_hist_sd();
            s_final_persisted = true;
        } else {
            save_state_sd();
        }
    }
    xSemaphoreGive(s_mtx);
    request_draw();
    return true;
}

bool quiz_tick(void)
{
    bool need = s_dirty.exchange(false);
    if (s_open.load() && s_mtx && xSemaphoreTake(s_mtx, 0) == pdTRUE) {
        if (s_phase == Phase::List && s_del_confirm_idx >= 0 &&
            esp_timer_get_time() > s_del_confirm_until_us) {
            s_del_confirm_idx = -1;
            s_del_confirm_until_us = 0;
            need = true;
        }
        xSemaphoreGive(s_mtx);
    }
    return need;
}

}  // namespace muse_eink

extern "C" cJSON *muse_eink_quiz_op_json(const char *action, cJSON *params, const char **err_code, const char **err_msg)
{
    using namespace muse_eink;
    if (!action || !action[0]) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "action required (load|start|status|result|clear)";
        return nullptr;
    }

    // Fast non-blocking status snapshot: zero SD I/O, never blocks on UI/touch mutex
    if (strcmp(action, "status") == 0) {
        bool loaded = false, done = false, has_res = false;
        int cur = 0, cnt = 0, stars = 0;
        char id[28] = {};
        char title[96] = {};
        portENTER_CRITICAL(&s_snap_mux);
        loaded = s_snap_loaded;
        done = s_snap_done;
        has_res = s_snap_has_res;
        cur = s_snap_cur;
        cnt = s_snap_cnt;
        stars = s_snap_stars;
        memcpy(id, s_snap_id, sizeof(id));
        memcpy(title, s_snap_title, sizeof(title));
        portEXIT_CRITICAL(&s_snap_mux);

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddBoolToObject(out, "active", s_open.load());
        if (loaded) {
            cJSON_AddStringToObject(out, "id", id);
            cJSON_AddStringToObject(out, "title", title);
            cJSON_AddNumberToObject(out, "current", cur);
            cJSON_AddNumberToObject(out, "total", cnt);
            cJSON_AddNumberToObject(out, "stars", stars);
            cJSON_AddBoolToObject(out, "done", done);
            cJSON_AddBoolToObject(out, "has_result", has_res);
        } else {
            cJSON_AddNullToObject(out, "id");
            cJSON_AddNumberToObject(out, "total", 0);
            cJSON_AddBoolToObject(out, "done", false);
            cJSON_AddBoolToObject(out, "has_result", false);
        }
        return out;
    }

    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    struct QuizGuard { ~QuizGuard() { xSemaphoreGive(s_mtx); } } guard;

    if (strcmp(action, "load") == 0) {
        if (!quiz_storage_dir(true)) {
            if (err_code) *err_code = "no_storage";
            if (err_msg) *err_msg = "SD and /storage unavailable";
            return nullptr;
        }
        cJSON *dj = params ? cJSON_GetObjectItem(params, "data") : nullptr;
        if (!cJSON_IsString(dj) || !dj->valuestring || !dj->valuestring[0]) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "data CSV required";
            return nullptr;
        }
        cJSON *idj = cJSON_GetObjectItem(params, "id");
        const char *forced_id = (cJSON_IsString(idj) && idj->valuestring) ? idj->valuestring : nullptr;
        const char *raw = dj->valuestring;
        size_t rlen = strlen(raw);
        if (!parse_quiz_csv(raw, rlen, forced_id, err_code, err_msg, true)) {
            return nullptr;
        }
        // Fresh load resets old state/result for same id
        char path[96];
        make_path(path, sizeof(path), s_id, "state"); remove(path);
        make_path(path, sizeof(path), s_id, "res"); remove(path);
        s_has_result_cache = false;
        s_q_graded = false;
        save_active_id(s_id);
        save_state_sd();
        scan_banks_sd();
        if (s_open.load()) {
            s_dirty.store(true);
            navigation_changed();
            request_draw();
        }
        ESP_LOGI(TAG, "loaded quiz id=%s count=%d shuffle=%d", s_id, s_count, s_shuffle ? 1 : 0);

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddStringToObject(out, "id", s_id);
        cJSON_AddStringToObject(out, "title", s_title);
        cJSON_AddNumberToObject(out, "count", s_count);
        cJSON_AddNumberToObject(out, "v", s_version);
        cJSON_AddBoolToObject(out, "shuffle", s_shuffle);
        if (s_who[0]) cJSON_AddStringToObject(out, "who", s_who);
        return out;
    }

    if (strcmp(action, "start") == 0) {
        cJSON *idj = params ? cJSON_GetObjectItem(params, "id") : nullptr;
        const char *req_id = (cJSON_IsString(idj) && idj->valuestring && idj->valuestring[0]) ? idj->valuestring : nullptr;
        if (req_id) {
            if (!valid_id(req_id)) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "invalid quiz id";
                return nullptr;
            }
            if (!s_loaded || strcmp(s_id, req_id) != 0) {
                if (!load_csv_sd(req_id)) {
                    if (err_code) *err_code = "not_found";
                    if (err_msg) *err_msg = "quiz id not found on SD";
                    return nullptr;
                }
                load_state_sd(req_id);
                save_active_id(req_id);
            }
        } else if (!s_loaded) {
            char aid[28] = {};
            if (load_active_id(aid, sizeof(aid)) && load_csv_sd(aid)) {
                load_state_sd(aid);
            } else {
                if (err_code) *err_code = "not_found";
                if (err_msg) *err_msg = "no quiz loaded";
                return nullptr;
            }
        }
        scan_banks_sd();
        s_has_result_cache = has_result_sd(s_id);
        s_q_graded = false;
        s_phase = s_done ? Phase::Done : Phase::Question;
        if (!s_done) {
            const int64_t now_start = esp_timer_get_time();
            if (s_start_us == 0) s_start_us = now_start;
            s_q_start_us = now_start;
        }
        sync_status_snapshot();
        s_open.store(true);
        s_dirty.store(true);
        navigation_changed();
        request_draw();

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddStringToObject(out, "id", s_id);
        cJSON_AddNumberToObject(out, "current", s_cur);
        cJSON_AddNumberToObject(out, "total", s_count);
        cJSON_AddBoolToObject(out, "done", s_done);
        return out;
    }

    if (strcmp(action, "result") == 0) {
        cJSON *idj = params ? cJSON_GetObjectItem(params, "id") : nullptr;
        char target_id[28] = {};
        if (cJSON_IsString(idj) && idj->valuestring && idj->valuestring[0]) {
            copy_utf8_safe(target_id, sizeof(target_id), idj->valuestring);
        } else if (s_loaded) {
            copy_utf8_safe(target_id, sizeof(target_id), s_id);
        } else {
            load_active_id(target_id, sizeof(target_id));
        }
        if (!valid_id(target_id)) {
            if (err_code) *err_code = "not_found";
            if (err_msg) *err_msg = "no quiz result available";
            return nullptr;
        }
        char rbuf[1024] = {};
        if (!read_result_sd(target_id, rbuf, sizeof(rbuf))) {
            if (s_loaded && s_done && strcmp(target_id, s_id) == 0 && format_result_buf(rbuf, sizeof(rbuf)) > 0) {
                // Fallback to in-memory result when SD read fails transiently
            } else {
                if (err_code) *err_code = "not_found";
                if (err_msg) *err_msg = "quiz result not ready";
                return nullptr;
            }
        }
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddStringToObject(out, "id", target_id);
        cJSON_AddStringToObject(out, "data", rbuf);
        return out;
    }

    if (strcmp(action, "clear") == 0) {
        cJSON *cf = params ? cJSON_GetObjectItem(params, "confirm") : nullptr;
        if (!cJSON_IsTrue(cf)) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "clear requires confirm=true";
            return nullptr;
        }
        bool closed_ui = false;
        cJSON *idj = params ? cJSON_GetObjectItem(params, "id") : nullptr;
        if (cJSON_IsString(idj) && idj->valuestring && idj->valuestring[0]) {
            if (!valid_id(idj->valuestring)) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "invalid quiz id";
                return nullptr;
            }
            delete_quiz_files(idj->valuestring);
            if (s_loaded && strcmp(s_id, idj->valuestring) == 0) {
                s_loaded = false;
                s_id[0] = '\0';
                s_count = 0;
                s_done = false;
                s_q_graded = false;
                s_final_persisted = false;
                s_has_result_cache = false;
                if (s_open.exchange(false)) closed_ui = true;
                sync_status_snapshot();
            }
            scan_banks_sd();
            if (s_open.load() && s_phase == Phase::List) {
                s_dirty.store(true);
                request_draw();
            }
        } else {
            const char *dir = quiz_storage_dir(false);
            if (dir) {
                DIR *d = opendir(dir);
                if (d) {
                    struct dirent *ent;
                    while ((ent = readdir(d)) != nullptr) {
                        if (ent->d_name[0] == '.') continue;
                        char fp[288];
                        snprintf(fp, sizeof(fp), "%s/%s", dir, ent->d_name);
                        remove(fp);
                    }
                    closedir(d);
                }
            }
            s_loaded = false;
            s_id[0] = '\0';
            s_count = 0;
            s_done = false;
            s_has_result_cache = false;
            if (s_open.exchange(false)) closed_ui = true;
            sync_status_snapshot();
        }
        if (closed_ui) {
            navigation_changed();
            request_draw();
        }
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddBoolToObject(out, "cleared", true);
        return out;
    }

    if (err_code) *err_code = "invalid_param";
    if (err_msg) *err_msg = "action must be load|start|status|result|clear";
    return nullptr;
}
