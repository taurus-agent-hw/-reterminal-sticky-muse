#pragma once
/* Consolidated NVS Store & Read-Before-Write Flash Wear Protection for Muse Sticky.
 * Provides:
 *  - Read-before-write helpers (skip Flash erase/program when value is unchanged)
 *  - Idempotent one-time consolidation of 13 legacy eink namespaces into 4 logical groups:
 *      ms_sys  (land, sticky_boot, sticky_cfg, sticky_ui, ui_bar)
 *      ms_comm (sticky_push, sticky_qr, sticky_ha, sticky_stk)
 *      ms_ime  (sticky_kbd, taurus_ime, taurus_mru)
 *      ms_apps (muse_games)
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "nvs.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

void muse_nvs_store_migrate_if_needed(void);

#ifdef ESP_PLATFORM
bool muse_nvs_set_u8_if_changed(nvs_handle_t h, const char *key, uint8_t val);
bool muse_nvs_set_i32_if_changed(nvs_handle_t h, const char *key, int32_t val);
bool muse_nvs_set_str_if_changed(nvs_handle_t h, const char *key, const char *val);
#endif

#ifdef __cplusplus
}
#endif
