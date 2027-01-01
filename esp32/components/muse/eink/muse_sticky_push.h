#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cJSON;

typedef struct {
    bool enabled;
    uint8_t start_hour;     /* 0..23, default 23 */
    uint8_t end_hour;       /* 0..23, default 7 */
    bool urgent_bypass;     /* default true */
} sticky_dnd_cfg_t;

typedef struct {
    bool sd_present;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    bool littlefs_mounted;
    uint64_t littlefs_total_bytes;
    uint64_t littlefs_free_bytes;
} sticky_storage_info_t;

typedef struct {
    const char *title;      /* optional UTF-8 */
    const char *body;       /* required UTF-8, <= 2048 B */
    int duration_s;         /* 0 = until tapped */
    uint8_t layout;         /* 0=message, 1=card, 2=big */
    bool urgent;            /* false=normal, true=urgent */
    const char *push_id;    /* optional dedup id */
    int64_t ts;             /* optional unix seconds (0 = use device clock) */
} muse_push_text_req_t;

typedef struct {
    bool ok;
    int pages;
    bool shown;
    bool deduped;
    const char *err_code;
    const char *err_msg;
} muse_push_text_resp_t;

/* GPIO 48 LEDC PWM Buzzer (non-blocking esp_timer pattern/beep) */
void sticky_buzzer_init(void);
void sticky_buzzer_rebind_pin(void);
void sticky_buzzer_beep_async(uint32_t ms);
bool sticky_buzzer_play_pattern(const int *ms_arr, int count, int volume_pct, bool force_unmute);
bool sticky_buzzer_tone(int freq_hz, uint32_t duration_ms, int volume_pct, bool force_unmute);
void sticky_buzzer_stop(void);

/* DND & Push / Wallpaper / Extended Settings (NVS persisted) */
void sticky_push_cfg_init(void);
void sticky_dnd_get(sticky_dnd_cfg_t *out);
void sticky_dnd_set(const sticky_dnd_cfg_t *cfg);
bool sticky_dnd_is_active(void);

bool sticky_settings_buzzer_muted(void);
void sticky_settings_set_buzzer_muted(bool muted);

bool sticky_settings_save_push_images(void);
void sticky_settings_set_save_push_images(bool save);

int sticky_settings_wakeup_interval_min(void);
int sticky_settings_kb_cand_count(void);
void sticky_settings_set_kb_cand_count(int n);
bool sticky_settings_kb_fuzzy_tone(void);
void sticky_settings_set_kb_fuzzy_tone(bool on);
bool sticky_settings_kb_learning(void);
void sticky_settings_set_kb_learning(bool on);
bool sticky_settings_lan_discover(void);
void sticky_settings_set_lan_discover(bool on);
int sticky_settings_sensors_interval_s(void);
void sticky_settings_set_sensors_interval_s(int sec);
float sticky_settings_alert_temp(void);
void sticky_settings_set_alert_temp(float c);
float sticky_settings_alert_hum(void);
void sticky_settings_set_alert_hum(float pct);
bool sticky_push_get_fallback_wallpaper(char *out_path, size_t cap);

struct cJSON *sticky_settings_get_json(struct cJSON *keys_arr);
bool sticky_settings_set_json(struct cJSON *params, int *out_applied);

/* Quick replies (NVS persisted, up to 12 items x 32 chars) */
struct cJSON *sticky_quick_reply_get_json(void);
bool sticky_quick_reply_set_json(struct cJSON *items_arr, const char **err_msg);

/* UTF-8 sanitizer (strips control chars, handles invalid bytes & 4-byte emoji) */
void sticky_sanitize_utf8(const char *src, char *dst, size_t dst_cap);

/* Flash-first (/storage) 4-gray image cache & sleep wallpaper */
bool sticky_push_save_image_bits(const uint8_t *bits, int w, int h, int64_t ts,
                                 char *out_path, size_t out_cap);
bool sticky_push_pin_wallpaper_bits(const uint8_t *bits, int w, int h, int64_t ts);
bool sticky_push_load_image_bits(const char *path, uint8_t **out_bits, int *out_w, int *out_h);
bool sticky_push_has_wallpaper(void);
int sticky_push_clear_images(bool include_wallpaper);
int sticky_push_list_images(char out_paths[][96], int64_t out_ts[], int max_items);
bool sticky_push_delete_image(const char *path);
bool sticky_push_pin_wallpaper_file(const char *path);

/* Conditional cold sync from Flash /storage -> SD /sdcard/muse (safe if no SD) */
int sticky_push_sync_to_sd(bool force);

/* Storage capacity query (Flash /storage + SD /sdcard) */
void sticky_storage_get_info(sticky_storage_info_t *out);

/* Diagnostic log ring buffer (PSRAM) */
void sticky_diag_log(const char *level, const char *msg);
struct cJSON *sticky_device_log_json(int lines, const char *level_filter);

/* Sensors history ring buffer (PSRAM) + SD CSV */
void sticky_sensors_record(float temp_c, float hum_pct);
struct cJSON *sticky_sensors_history_json(int hours, int interval_s);

/* Safe /sdcard/muse & /storage file operations (files.*) */
bool sticky_normalize_muse_path(const char *raw_path, char *out_path, size_t out_cap, bool write_op);
struct cJSON *sticky_files_list_json(const char *dir, int limit, int offset, const char **err_code);
bool sticky_files_write_b64(const char *path, const char *data_b64, int64_t offset, bool append,
                            const char *expected_sha256, size_t *out_bytes, const char **err_code);
struct cJSON *sticky_files_read_b64(const char *path, int64_t offset, size_t length, const char **err_code);
bool sticky_files_delete(const char *path, const char **err_code);
bool sticky_files_mkdir(const char *path, const char **err_code);

/* User Zhuyin learned dictionary (dict.* via NVS taurus_ime/ctx_v1, with sticky_kbd read fallback) */
struct cJSON *sticky_dict_export_json(const char **err_code);
bool sticky_dict_import_json(struct cJSON *params, int *out_count, const char **err_code);
struct cJSON *sticky_dict_list_json(int limit, int offset);
bool sticky_dict_clear(void);

/* Full backup export/import (backup.*) */
struct cJSON *sticky_backup_export_json(const char **err_code);
bool sticky_backup_import(const char *path, const char **err_code);

/* Network & Selftest helpers */
void sticky_get_ip_str(char *out, size_t cap);
struct cJSON *sticky_net_status_json(void);
struct cJSON *sticky_device_selftest_json(void);

/* Push text, card & history API (implemented in muse_eink_taurus_chat.cpp) */
void muse_eink_push_text(const muse_push_text_req_t *req, muse_push_text_resp_t *resp);
void muse_eink_push_card(const char *kind, struct cJSON *fields, const char *push_id,
                         int64_t ts, muse_push_text_resp_t *resp);
void muse_eink_record_push_image(const char *image_path, int64_t ts);
int muse_eink_push_unread_count(void);
void muse_eink_last_push_id(char *out, size_t cap);

struct cJSON *muse_eink_history_list_json(int limit, int offset, const char *source_filter);
struct cJSON *muse_eink_history_read_json(const char *id_str);
int muse_eink_history_mark_read(const char *id_str);
bool muse_eink_history_delete(const char *id_str);
int muse_eink_history_clear(const char *source_filter);
bool muse_eink_history_export(const char *format, char *out_path, size_t path_cap, size_t *out_bytes);
int muse_eink_history_import_json(struct cJSON *items_arr, int *out_skipped);
void muse_eink_taurus_reload_quick_reply(void);
void muse_eink_taurus_reload_dict(void);

/* Display & device UI controls (implemented in muse_eink_ui.cpp) */
bool muse_eink_show_saved_g4(const char *path);
void muse_eink_force_refresh(bool full);
bool muse_eink_show_local_file(const char *path, int *out_ms);
int muse_eink_slideshow_ctrl(const char *action, const char *dir, int interval_s, bool shuffle);
void muse_eink_clear_to_home(void);
void muse_eink_device_find(int seconds);
const char *muse_eink_power_tier_name(void);
const char *muse_eink_battery_care_label(void);

/* Sticky Notes compact Tuple JSON + single-item patch RPC (implemented in muse_eink_notes.cpp) */
struct cJSON *muse_eink_notes_ls_json(void);
struct cJSON *muse_eink_notes_get_json(int slot, const char **err_code, const char **err_msg);
struct cJSON *muse_eink_notes_patch_json(struct cJSON *params, const char **err_code, const char **err_msg);

/* Home Assistant Muse AI bridge (implemented in muse_eink_ha.cpp) */
struct cJSON *muse_eink_ha_list_json(void);
struct cJSON *muse_eink_ha_list_json_opts(bool compact);

/* Stocks watchlist compact Tuple JSON & single-slot patch (muse_eink_stocks.cpp) */
struct cJSON *muse_eink_stocks_ls_json(struct cJSON *params, const char **err_code, const char **err_msg);
struct cJSON *muse_eink_stocks_patch_json(struct cJSON *params, const char **err_code, const char **err_msg);

/* Pomodoro focus timer control JSON (muse_eink_pomodoro.cpp) */
struct cJSON *muse_eink_pomo_ctrl_json(struct cJSON *params, const char **err_code, const char **err_msg);
struct cJSON *muse_eink_quiz_op_json(const char *action, struct cJSON *params, const char **err_code, const char **err_msg);
struct cJSON *muse_eink_ha_control_json(const char *target, const char *op, int pct, int kelvin, char *err_code, size_t err_cap);

#ifdef __cplusplus
}
#endif
