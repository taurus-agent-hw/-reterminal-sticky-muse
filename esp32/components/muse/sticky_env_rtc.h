#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t valid;
    uint8_t hour;
    uint8_t min;
    uint8_t month;      /* 1..12 */
    uint8_t mday;       /* 1..31 */
    uint8_t wday;       /* 0=Sun..6=Sat */
    uint8_t is_24h;
    int16_t temp_x10;   /* INT16_MIN if unavailable */
    int16_t rh_x10;     /* INT16_MIN if unavailable */
    int8_t  batt_pct;   /* -1 if unavailable */
} sticky_clock_snap_t;

/* Release all GPIO deep-sleep holds left by a prior Sticky deep sleep cycle.
 * Must be called early in app_main() right after sticky_power_hold(). */
void sticky_release_sleep_holds(void);

/* Ensure the shared sensor I2C1 bus (SDA=GPIO1, SCL=GPIO0) is ready. */
bool sticky_sensor_bus_ensure(void);
bool sticky_sensor_bus_lock(uint32_t timeout_ms);
void sticky_sensor_bus_unlock(void);

/* Hardware PCF8563 RTC (@0x51) UTC read/write. */
bool sticky_rtc_read_utc(time_t *out_utc);
bool sticky_rtc_write_utc(time_t utc);

/* Sync ESP32 system clock from PCF8563 if RTC holds a valid time (>= 2024). */
bool sticky_rtc_sync_system_clock(void);

/* Onboard Sensirion SHT40 (@0x44) temperature (C) and humidity (%RH). */
bool sticky_sht40_read_now(float *temp_c, float *rh_pct);
bool sticky_sht40_get_cached(float *temp_c, float *rh_pct, bool force_refresh);

/* Lightweight BQ27220 (@0x55) state-of-charge read for deep-sleep wakeups. */
bool sticky_bq27220_read_pct(int *out_pct);

/* Check if this boot is a Deep-Sleep Clock 1-minute timer wakeup (and USB not plugged in). */
bool sticky_ds_clock_is_timer_wake(void);

/* Clear Deep-Sleep Clock active flag (e.g. when user wakes via button or USB). */
void sticky_ds_clock_clear(void);
void sticky_ds_clock_set_hold_image(bool hold);
bool sticky_ds_clock_is_holding_image(void);

/* Read/write persisted RTC_DATA snapshot & offset for zero-flash partial refresh. */
void sticky_ds_clock_get_state(int16_t *offset_min, bool *is_24h, uint16_t *ticks_since_clean,
                               sticky_clock_snap_t *prev_snap);
void sticky_ds_clock_save_snap(const sticky_clock_snap_t *snap, uint16_t ticks_since_clean);
void sticky_ds_weather_set(const char *summary);
bool sticky_ds_weather_get(char *out, size_t cap);

/* Enter hardware-safe reTerminal Sticky Deep Sleep until next wake boundary
 * or any side button press (AI=GPIO4, Up=GPIO5, Down=GPIO6), or USB plug-in (GPIO9).
 * Returns false (aborting sleep) if USB VBUS is already present; otherwise does not return. */
bool sticky_enter_deep_sleep_clock_ex(int16_t offset_min, bool is_24h, bool pause_charge,
                                      const sticky_clock_snap_t *snap, uint16_t ticks_since_clean,
                                      int current_sec, int force_sleep_sec);
void sticky_enter_deep_sleep_clock(int16_t offset_min, bool is_24h, bool pause_charge,
                                   const sticky_clock_snap_t *snap, uint16_t ticks_since_clean,
                                   int current_sec);
void sticky_sd_prepare_sleep(void);

/* Fast Deep-Sleep Clock tick handler (implemented in muse_eink_ui.cpp).
 * Returns true if it handled a timer wake and re-entered deep sleep (never returns),
 * or false to continue normal full Muse boot. */
bool muse_eink_sticky_ds_clock_boot_check(void);


/* Hybrid Deep-Sleep Clock mode persisted in NVS:
 * 0 = Hybrid (Daytime light standby; Battery Night 23:00-06:59 after 5m -> Deep Sleep) [default]
 * 1 = Light Only (never enter Deep Sleep; keep Wi-Fi connected, suppress wifi_nap)
 * 2 = Aggressive Deep Sleep (on battery, enter Deep Sleep after 3m anytime) */
uint8_t sticky_get_ds_mode(void);
void sticky_set_ds_mode(uint8_t mode);
uint8_t sticky_cycle_ds_mode(void);
const char *sticky_ds_mode_label(uint8_t mode);

/* Sleep screen display style persisted in NVS ("ds_style"):
 * 0 = Pure Sleep Clock (default), 1 = Deep-Sleep Calendar,
 * 2 = Photo Frame Clock, 3 = Album Photo (clean) */
uint8_t sticky_get_ds_style(void);
void sticky_set_ds_style(uint8_t style);
uint8_t sticky_cycle_ds_style(void);
const char *sticky_ds_style_label(uint8_t style);

/* Deep-Sleep Clock refresh cadence persisted in NVS ("ds_cadence"):
 * 0 = Hourly Roman numerals (extreme battery life, ~2-3.5 months) [default]
 * 1 = Daytime per-minute HH:MM fast partial refresh (desk clock, ~24-37 days) */
uint8_t sticky_get_ds_clock_cadence(void);
void sticky_set_ds_clock_cadence(uint8_t cadence);
uint8_t sticky_cycle_ds_clock_cadence(void);
const char *sticky_ds_clock_cadence_label(uint8_t cadence);

/* Periodic Wi-Fi wake behavior persisted in NVS ("ds_sync_mode"):
 * 0 = Do not wake for sync (max battery; stays in sleep clock) [default]
 * 1 = Legacy full cold boot (returns false from ds_clock_boot_check) */
uint8_t sticky_get_ds_sync_mode(void);
void sticky_set_ds_sync_mode(uint8_t mode);
uint8_t sticky_cycle_ds_sync_mode(void);
const char *sticky_ds_sync_mode_label(uint8_t mode);

/* Configurable USB PCB self-heating temperature compensation (0.0..5.0 C, default 2.0 C). */
float sticky_get_usb_temp_offset_c(void);
void sticky_set_usb_temp_offset_c(float offset_c);

#ifdef __cplusplus
}
#endif
