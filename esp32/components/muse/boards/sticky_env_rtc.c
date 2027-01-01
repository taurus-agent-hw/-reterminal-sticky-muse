#include "sticky_env_rtc.h"
#include "../eink/taurus/sticky_bq27220.h"

#include <math.h>
#include <string.h>
#include <sys/time.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "sticky.env_rtc";

extern int sticky_settings_wakeup_interval_min(void) __attribute__((weak));

#define PIN_SENSOR_SDA GPIO_NUM_1
#define PIN_SENSOR_SCL GPIO_NUM_0
#define PIN_BTN_AI     GPIO_NUM_4
#define PIN_BTN_UP     GPIO_NUM_5
#define PIN_BTN_DOWN   GPIO_NUM_6
#define PIN_USB_DET    GPIO_NUM_9
#define PIN_SD_PWR     GPIO_NUM_10
#define PIN_EPD_RST    GPIO_NUM_17
#define PIN_PDM_EN     GPIO_NUM_38
#define PIN_CHG_EN     GPIO_NUM_39
#define PIN_TOUCH_EN   GPIO_NUM_42
#define PIN_PWR_HOLD   GPIO_NUM_45
#define PIN_PWR_LOCK   GPIO_NUM_46
#define PIN_EP_PWR_EN  GPIO_NUM_47

#define ADDR_SHT40     0x44
#define ADDR_PCF8563   0x51
#define ADDR_BQ27220   STICKY_BQ27220_ADDR

#define DS_CLOCK_MAGIC 0x53434C4Bu /* "SCLK" */

typedef struct {
    uint32_t magic;
    uint8_t  active;
    int16_t  offset_min;
    uint8_t  is_24h;
    uint16_t ticks_since_clean;
    uint8_t  hold_image;
    sticky_clock_snap_t prev;
    uint8_t  wx_valid;
    char     wx_summary[72];
} sticky_ds_clock_rtc_t;

static RTC_DATA_ATTR sticky_ds_clock_rtc_t s_ds_rtc;

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev_rtc;
static i2c_master_dev_handle_t s_dev_sht;
static SemaphoreHandle_t s_i2c_lock;
static portMUX_TYPE s_i2c_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void ensure_i2c_lock(void)
{
    if (s_i2c_lock) return;
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    portENTER_CRITICAL(&s_i2c_lock_mux);
    if (!s_i2c_lock) {
        s_i2c_lock = m;
        m = NULL;
    }
    portEXIT_CRITICAL(&s_i2c_lock_mux);
    if (m) vSemaphoreDelete(m);
}

bool sticky_sensor_bus_lock(uint32_t timeout_ms)
{
    ensure_i2c_lock();
    if (!s_i2c_lock) return false;
    return xSemaphoreTake(s_i2c_lock, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void sticky_sensor_bus_unlock(void)
{
    if (s_i2c_lock) xSemaphoreGive(s_i2c_lock);
}
static i2c_master_dev_handle_t s_dev_bq;

static bool    s_sht_valid;
static float   s_sht_temp;
static float   s_sht_rh;
static int64_t s_sht_last_us;

/* ---- Pure UTC civil date/time helpers (no TZ side effects) ---- */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= (m <= 2) ? 1 : 0;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    z += 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    unsigned doe = (unsigned)(z - era * 146097LL);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y0 = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    *d = doy - (153u * mp + 2u) / 5u + 1u;
    *m = mp + (mp < 10u ? 3u : (unsigned)-9);
    *y = y0 + (*m <= 2u ? 1 : 0);
}

static uint8_t bcd_to_bin(uint8_t v) { return (uint8_t)(((v >> 4) * 10u) + (v & 0x0Fu)); }
static uint8_t bin_to_bcd(uint8_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }

static uint8_t sht40_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

void sticky_sd_prepare_sleep(void) __attribute__((weak));

void sticky_release_sleep_holds(void)
{
    gpio_deep_sleep_hold_dis();
    static const gpio_num_t kHoldPins[] = {
        GPIO_NUM_2,  GPIO_NUM_3,  GPIO_NUM_4,  GPIO_NUM_5,  GPIO_NUM_6,  GPIO_NUM_8,
        GPIO_NUM_9,  GPIO_NUM_10, GPIO_NUM_11, GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14,
        GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_18, GPIO_NUM_19, GPIO_NUM_20,
        GPIO_NUM_21, GPIO_NUM_38, GPIO_NUM_39, GPIO_NUM_41, GPIO_NUM_42, GPIO_NUM_45,
        GPIO_NUM_46, GPIO_NUM_47, GPIO_NUM_48,
    };
    for (size_t i = 0; i < sizeof(kHoldPins) / sizeof(kHoldPins[0]); i++) {
        gpio_num_t p = kHoldPins[i];
        gpio_hold_dis(p);
        if (rtc_gpio_is_valid_gpio(p)) {
            rtc_gpio_hold_dis(p);
            rtc_gpio_deinit(p);
        }
    }
}

bool sticky_sensor_bus_ensure(void)
{
    if (s_bus) return true;
    esp_err_t err = i2c_master_get_bus_handle(I2C_NUM_1, &s_bus);
    if (err != ESP_OK || !s_bus) {
        const i2c_master_bus_config_t cfg = {
            .i2c_port = I2C_NUM_1,
            .sda_io_num = PIN_SENSOR_SDA,
            .scl_io_num = PIN_SENSOR_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        err = i2c_new_master_bus(&cfg, &s_bus);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "I2C1 init failed: %s", esp_err_to_name(err));
            s_bus = NULL;
            return false;
        }
    }
    return true;
}

static bool ensure_dev(i2c_master_dev_handle_t *dev, uint8_t addr)
{
    if (*dev) return true;
    if (!sticky_sensor_bus_ensure()) return false;
    if (i2c_master_probe(s_bus, addr, 50) != ESP_OK) return false;
    const i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(s_bus, &dc, dev) == ESP_OK;
}

bool sticky_rtc_read_utc(time_t *out_utc)
{
    if (!out_utc) return false;
    if (!sticky_sensor_bus_lock(150)) return false;
    if (!ensure_dev(&s_dev_rtc, ADDR_PCF8563)) { sticky_sensor_bus_unlock(); return false; }
    uint8_t reg = 0x02;
    uint8_t raw[7] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_dev_rtc, &reg, 1, raw, sizeof(raw), 100);
    sticky_sensor_bus_unlock();
    if (err != ESP_OK) {
        return false;
    }
    if (raw[0] & 0x80u) {
        return false; /* VL bit set: PCF8563 lost power / clock integrity compromised */
    }
    int sec = bcd_to_bin(raw[0] & 0x7Fu);
    int min = bcd_to_bin(raw[1] & 0x7Fu);
    int hr  = bcd_to_bin(raw[2] & 0x3Fu);
    int day = bcd_to_bin(raw[3] & 0x3Fu);
    int mon = bcd_to_bin(raw[5] & 0x1Fu);
    int yr  = 2000 + bcd_to_bin(raw[6]);
    if (yr < 2024 || yr > 2099 || mon < 1 || mon > 12 || day < 1 || day > 31 ||
        hr > 23 || min > 59 || sec > 59) {
        return false;
    }
    int64_t days = days_from_civil(yr, (unsigned)mon, (unsigned)day);
    *out_utc = (time_t)(days * 86400LL + hr * 3600LL + min * 60LL + sec);
    return true;
}

bool sticky_rtc_write_utc(time_t utc)
{
    if (utc < 1704067200LL) return false; /* < 2024-01-01 */
    if (!sticky_sensor_bus_lock(150)) return false;
    if (!ensure_dev(&s_dev_rtc, ADDR_PCF8563)) { sticky_sensor_bus_unlock(); return false; }
    int64_t sec_total = (int64_t)utc;
    int64_t days = sec_total / 86400LL;
    int64_t rem  = sec_total % 86400LL;
    if (rem < 0) { rem += 86400LL; days -= 1; }
    int yr = 2024;
    unsigned mon = 1, day = 1;
    civil_from_days(days, &yr, &mon, &day);
    if (yr < 2000 || yr > 2099) { sticky_sensor_bus_unlock(); return false; }
    int hr  = (int)(rem / 3600LL);
    int min = (int)((rem % 3600LL) / 60LL);
    int sec = (int)(rem % 60LL);
    int wday = (int)((days + 4LL) % 7LL);
    if (wday < 0) wday += 7;

    uint8_t buf[8];
    buf[0] = 0x02;
    buf[1] = bin_to_bcd((uint8_t)sec) & 0x7Fu; /* clear VL bit */
    buf[2] = bin_to_bcd((uint8_t)min);
    buf[3] = bin_to_bcd((uint8_t)hr);
    buf[4] = bin_to_bcd((uint8_t)day);
    buf[5] = (uint8_t)(wday & 0x07u);
    buf[6] = bin_to_bcd((uint8_t)mon);
    buf[7] = bin_to_bcd((uint8_t)(yr - 2000));
    esp_err_t err = i2c_master_transmit(s_dev_rtc, buf, sizeof(buf), 100);
    sticky_sensor_bus_unlock();
    if (err != ESP_OK) {
        return false;
    }
    ESP_LOGI(TAG, "PCF8563 synced UTC: %04d-%02u-%02u %02d:%02d:%02d", yr, mon, day, hr, min, sec);
    return true;
}

bool sticky_rtc_sync_system_clock(void)
{
    time_t utc = 0;
    if (!sticky_rtc_read_utc(&utc)) return false;
    struct timeval tv = { .tv_sec = utc, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "System clock seeded from PCF8563 UTC=%lld", (long long)utc);
    return true;
}

bool sticky_sht40_read_now(float *temp_c, float *rh_pct)
{
    if (!sticky_sensor_bus_lock(150)) return false;
    if (!ensure_dev(&s_dev_sht, ADDR_SHT40)) { sticky_sensor_bus_unlock(); return false; }
    uint8_t cmd = 0xFD; /* High-precision single-shot measurement */
    if (i2c_master_transmit(s_dev_sht, &cmd, 1, 100) != ESP_OK) { sticky_sensor_bus_unlock(); return false; }
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) vTaskDelay(pdMS_TO_TICKS(12));
    else esp_rom_delay_us(12000);
    uint8_t raw[6] = {0};
    esp_err_t err = i2c_master_receive(s_dev_sht, raw, sizeof(raw), 100);
    sticky_sensor_bus_unlock();
    if (err != ESP_OK) return false;
    if (sht40_crc8(raw, 2) != raw[2] || sht40_crc8(raw + 3, 2) != raw[5]) return false;

    uint16_t rt = (uint16_t)((raw[0] << 8) | raw[1]);
    uint16_t rh = (uint16_t)((raw[3] << 8) | raw[4]);
    float tc = -45.0f + 175.0f * (float)rt / 65535.0f;
    float hp = -6.0f + 125.0f * (float)rh / 65535.0f;
    /* Compensate PCB self-heating (default 2.0 C, configurable 0.0..5.0 C) when USB VBUS is plugged in */
    if (gpio_get_level(PIN_USB_DET) != 0) {
        tc -= sticky_get_usb_temp_offset_c();
    }
    if (hp < 0.0f) hp = 0.0f;
    if (hp > 100.0f) hp = 100.0f;
    if (!isfinite(tc) || !isfinite(hp)) return false;

    s_sht_temp = tc;
    s_sht_rh = hp;
    s_sht_valid = true;
    s_sht_last_us = esp_timer_get_time();
    if (temp_c) *temp_c = tc;
    if (rh_pct) *rh_pct = hp;
    return true;
}

bool sticky_sht40_get_cached(float *temp_c, float *rh_pct, bool force_refresh)
{
    int64_t now = esp_timer_get_time();
    if (force_refresh || !s_sht_valid || (now - s_sht_last_us) >= 50000000LL) {
        sticky_sht40_read_now(NULL, NULL);
    }
    if (!s_sht_valid) return false;
    if (temp_c) *temp_c = s_sht_temp;
    if (rh_pct) *rh_pct = s_sht_rh;
    return true;
}

bool sticky_bq27220_read_pct(int *out_pct)
{
    if (!out_pct) return false;
    if (!sticky_sensor_bus_lock(150)) return false;
    if (!ensure_dev(&s_dev_bq, STICKY_BQ27220_ADDR)) { sticky_sensor_bus_unlock(); return false; }
    uint8_t reg = STICKY_BQ27220_REG_SOC;
    uint8_t data[2] = {0};
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        err = i2c_master_transmit_receive(s_dev_bq, &reg, 1, data, 2, 100);
        if (err == ESP_OK) break;
        if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) vTaskDelay(pdMS_TO_TICKS(5));
    }
    sticky_sensor_bus_unlock();
    if (err != ESP_OK) return false;
    uint16_t soc = sticky_bq27220_le16(data);
    if (!sticky_bq27220_valid_soc(soc)) return false;
    *out_pct = (int)soc;
    return true;
}

bool sticky_ds_clock_is_timer_wake(void)
{
    if ((esp_sleep_get_wakeup_causes() & (1U << ESP_SLEEP_WAKEUP_TIMER)) == 0) return false;
    if (s_ds_rtc.magic != DS_CLOCK_MAGIC || !s_ds_rtc.active) return false;
    /* If USB was plugged in while sleeping, exit deep-sleep clock and boot full Muse */
    const gpio_config_t usb_in = {
        .pin_bit_mask = 1ULL << PIN_USB_DET,
        .mode = GPIO_MODE_INPUT,
    };
    gpio_config(&usb_in);
    if (gpio_get_level(PIN_USB_DET) != 0) {
        s_ds_rtc.active = 0;
        return false;
    }
    return true;
}

void sticky_ds_clock_clear(void)
{
    s_ds_rtc.active = 0;
    s_ds_rtc.hold_image = 0;
}

void sticky_ds_clock_set_hold_image(bool hold)
{
    s_ds_rtc.hold_image = hold ? 1 : 0;
}

bool sticky_ds_clock_is_holding_image(void)
{
    return (s_ds_rtc.magic == DS_CLOCK_MAGIC) && (s_ds_rtc.hold_image != 0);
}

void sticky_ds_clock_get_state(int16_t *offset_min, bool *is_24h, uint16_t *ticks_since_clean,
                               sticky_clock_snap_t *prev_snap)
{
    bool ok = (s_ds_rtc.magic == DS_CLOCK_MAGIC);
    if (offset_min) *offset_min = ok ? s_ds_rtc.offset_min : 480;
    if (is_24h) *is_24h = ok ? (s_ds_rtc.is_24h != 0) : true;
    if (ticks_since_clean) *ticks_since_clean = ok ? s_ds_rtc.ticks_since_clean : 0;
    if (prev_snap) {
        if (ok) *prev_snap = s_ds_rtc.prev;
        else memset(prev_snap, 0, sizeof(*prev_snap));
    }
}

void sticky_ds_clock_save_snap(const sticky_clock_snap_t *snap, uint16_t ticks_since_clean)
{
    s_ds_rtc.magic = DS_CLOCK_MAGIC;
    s_ds_rtc.ticks_since_clean = ticks_since_clean;
    if (snap) s_ds_rtc.prev = *snap;
}

void sticky_ds_weather_set(const char *summary)
{
    if (s_ds_rtc.magic != DS_CLOCK_MAGIC) {
        s_ds_rtc.offset_min = 480;
        s_ds_rtc.is_24h = 1;
        s_ds_rtc.magic = DS_CLOCK_MAGIC;
    }
    nvs_handle_t nh = 0;
    if (summary && summary[0]) {
        s_ds_rtc.wx_valid = 1;
        strlcpy(s_ds_rtc.wx_summary, summary, sizeof(s_ds_rtc.wx_summary));
        if (nvs_open("sticky_wx", NVS_READWRITE, &nh) == ESP_OK) {
            nvs_set_str(nh, "summary", s_ds_rtc.wx_summary);
            nvs_commit(nh);
            nvs_close(nh);
        }
    } else {
        s_ds_rtc.wx_valid = 0;
        s_ds_rtc.wx_summary[0] = '\0';
        if (nvs_open("sticky_wx", NVS_READWRITE, &nh) == ESP_OK) {
            nvs_erase_key(nh, "summary");
            nvs_commit(nh);
            nvs_close(nh);
        }
    }
}

bool sticky_ds_weather_get(char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (s_ds_rtc.magic == DS_CLOCK_MAGIC && s_ds_rtc.wx_valid && s_ds_rtc.wx_summary[0]) {
        strlcpy(out, s_ds_rtc.wx_summary, cap);
        return true;
    }
    /* Fallback to NVS Flash after cold boot, reset, or RTC magic mismatch */
    nvs_handle_t nh = 0;
    if (nvs_open("sticky_wx", NVS_READONLY, &nh) == ESP_OK) {
        size_t len = sizeof(s_ds_rtc.wx_summary);
        if (nvs_get_str(nh, "summary", s_ds_rtc.wx_summary, &len) == ESP_OK && s_ds_rtc.wx_summary[0]) {
            nvs_close(nh);
            if (s_ds_rtc.magic != DS_CLOCK_MAGIC) {
                s_ds_rtc.offset_min = 480;
                s_ds_rtc.is_24h = 1;
                s_ds_rtc.magic = DS_CLOCK_MAGIC;
            }
            s_ds_rtc.wx_valid = 1;
            strlcpy(out, s_ds_rtc.wx_summary, cap);
            return true;
        }
        nvs_close(nh);
    }
    return false;
}

static void wait_buttons_released(void)
{
    const gpio_num_t btns[3] = { PIN_BTN_AI, PIN_BTN_UP, PIN_BTN_DOWN };
    for (int i = 0; i < 3; i++) {
        gpio_config_t ic = {
            .pin_bit_mask = 1ULL << btns[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        gpio_config(&ic);
    }
    int64_t t0 = esp_timer_get_time();
    int64_t high_since = 0;
    while ((esp_timer_get_time() - t0) < 2000000LL) {
        bool all_high = (gpio_get_level(PIN_BTN_AI) == 1) &&
                        (gpio_get_level(PIN_BTN_UP) == 1) &&
                        (gpio_get_level(PIN_BTN_DOWN) == 1);
        if (all_high) {
            if (high_since == 0) high_since = esp_timer_get_time();
            else if ((esp_timer_get_time() - high_since) >= 50000LL) break;
        } else {
            high_since = 0;
        }
        esp_rom_delay_us(5000);
    }
}

bool sticky_enter_deep_sleep_clock_ex(int16_t offset_min, bool is_24h, bool pause_charge,
                                      const sticky_clock_snap_t *snap, uint16_t ticks_since_clean,
                                      int current_sec, int force_sleep_sec)
{
    /* Abort immediately if USB VBUS is present so we never deep-sleep while plugged in. */
    const gpio_config_t usb_in = {
        .pin_bit_mask = 1ULL << PIN_USB_DET,
        .mode = GPIO_MODE_INPUT,
    };
    gpio_config(&usb_in);
    if (gpio_get_level(PIN_USB_DET) != 0) {
        s_ds_rtc.active = 0;
        s_ds_rtc.hold_image = 0;
        ESP_LOGI(TAG, "Deep sleep aborted: USB VBUS detected before entry");
        return false;
    }

    s_ds_rtc.magic = DS_CLOCK_MAGIC;
    s_ds_rtc.active = 1;
    s_ds_rtc.offset_min = offset_min;
    s_ds_rtc.is_24h = is_24h ? 1 : 0;
    s_ds_rtc.ticks_since_clean = ticks_since_clean;
    if (snap) s_ds_rtc.prev = *snap;

    int cs = (current_sec >= 0 && current_sec < 60) ? current_sec : 0;
    const bool per_min = (sticky_get_ds_clock_cadence() == 1);
    int sec_to_next = per_min ? 60 : 3600;
    if (force_sleep_sec > 0) {
        sec_to_next = force_sleep_sec;
        if (sec_to_next < 15) sec_to_next = 15;
        if (sec_to_next > 3600) sec_to_next = 3600;
    } else if (snap && snap->valid) {
        /* At night (23:00-06:59), always wake once per hour on HH:00:02 (Roman numeral only, zero Wi-Fi).
         * During daytime (07:00-22:59), align to wall-clock 00/15/30/45 when push-wake is enabled,
         * or every minute in per-minute mode. */
        bool late_night = (snap->hour >= 23) || (snap->hour < 7);
        bool tick_per_min = per_min && !late_night;
        int interval_min = tick_per_min ? 1 : 60;
        if (!late_night && !tick_per_min && sticky_get_ds_sync_mode() == 1 && sticky_settings_wakeup_interval_min) {
            int wk = sticky_settings_wakeup_interval_min();
            if (wk == 15 || wk == 30 || wk == 60) {
                interval_min = wk;
            }
        }
        int min_to_next = interval_min - (snap->min % interval_min);
        /* Add +2s cushion for wall-clock slot alignment so RC wake jitter lands past :00/:15/:30/:45. */
        sec_to_next = min_to_next * 60 - cs + (tick_per_min ? 0 : 2);
        if (sec_to_next < 15) {
            /* On an early RC wake near a slot boundary (e.g. HH:59:50), wait 15s to cross cleanly
             * instead of jumping a whole slot/hour ahead. */
            sec_to_next = tick_per_min ? (sec_to_next + interval_min * 60) : 15;
        }
        if (sec_to_next > 3600) sec_to_next = 3600;
    } else {
        sec_to_next = (per_min ? 300 : 3600) - cs;
        if (sec_to_next < 15) sec_to_next = per_min ? 300 : 3600;
    }
    uint64_t timer_us = (uint64_t)sec_to_next * 1000000ULL;

    ESP_LOGI(TAG, "Entering Hybrid Deep-Sleep Clock (wake in %d s or side button)", sec_to_next);
    wait_buttons_released();

    /* Re-check USB after waiting for button release before unmounting SD / latching rails. */
    if (gpio_get_level(PIN_USB_DET) != 0) {
        s_ds_rtc.active = 0;
        s_ds_rtc.hold_image = 0;
        ESP_LOGI(TAG, "Deep sleep aborted: USB VBUS detected after button release");
        return false;
    }

    if (sticky_sd_prepare_sleep) sticky_sd_prepare_sleep();

    /* Latch main power rails (exact Taurus Sticky verified sequence) */
    gpio_set_direction(PIN_PWR_HOLD, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_PWR_HOLD, 1);
    gpio_hold_en(PIN_PWR_HOLD);

    gpio_set_direction(PIN_PWR_LOCK, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_PWR_LOCK, 1);
    gpio_hold_en(PIN_PWR_LOCK);

    gpio_set_direction(PIN_CHG_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_CHG_EN, pause_charge ? 1 : 0);
    gpio_hold_en(PIN_CHG_EN);

    /* Drive non-RTC power rails, GT911 RST (GPIO41) and piezo buzzer (GPIO48)
     * strictly LOW with pad hold during deep sleep. GPIO41/48 are NOT RTC GPIOs on
     * ESP32-S3, so putting them in kIsoPins caused gpio_reset_pin() to leave them
     * floating High-Z (causing buzzer hum/leakage and back-powering). */
    static const gpio_num_t kOffRails[] = {
        PIN_EP_PWR_EN, PIN_EPD_RST, PIN_SD_PWR, PIN_TOUCH_EN, PIN_PDM_EN,
        GPIO_NUM_41, GPIO_NUM_48,
    };
    for (size_t i = 0; i < sizeof(kOffRails) / sizeof(kOffRails[0]); i++) {
        gpio_reset_pin(kOffRails[i]);
        gpio_set_direction(kOffRails[i], GPIO_MODE_OUTPUT);
        gpio_set_level(kOffRails[i], 0);
        gpio_hold_en(kOffRails[i]);
    }
    gpio_deep_sleep_hold_en();

    /* Isolate RTC-capable Touch I2C / SPI / EPD (incl. BUSY GPIO18) / PDM pins to minimize sleep current */
    static const gpio_num_t kIsoPins[] = {
        GPIO_NUM_2,  GPIO_NUM_3,  GPIO_NUM_8,  GPIO_NUM_11, GPIO_NUM_12, GPIO_NUM_13,
        GPIO_NUM_14, GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_18, GPIO_NUM_19, GPIO_NUM_20,
        GPIO_NUM_21,
    };
    for (size_t i = 0; i < sizeof(kIsoPins) / sizeof(kIsoPins[0]); i++) {
        gpio_reset_pin(kIsoPins[i]);
        if (rtc_gpio_is_valid_gpio(kIsoPins[i])) {
            rtc_gpio_isolate(kIsoPins[i]);
        }
    }

    /* Arm EXT1 ANY_LOW wakeup on all 3 side buttons (AI, Up, Down) */
    const gpio_num_t kWakeBtns[3] = { PIN_BTN_AI, PIN_BTN_UP, PIN_BTN_DOWN };
    uint64_t wake_mask = 0;
    for (int i = 0; i < 3; i++) {
        rtc_gpio_init(kWakeBtns[i]);
        rtc_gpio_set_direction(kWakeBtns[i], RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis(kWakeBtns[i]);
        rtc_gpio_pullup_en(kWakeBtns[i]);
        wake_mask |= (1ULL << (int)kWakeBtns[i]);
    }

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);
    /* Arm EXT0 HIGH wakeup on PIN_USB_DET (GPIO9) so plugging in USB wakes immediately.
     * If USB appeared during rail isolation, release holds and restart into full Muse. */
    rtc_gpio_init(PIN_USB_DET);
    rtc_gpio_set_direction(PIN_USB_DET, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pulldown_dis(PIN_USB_DET);
    rtc_gpio_pullup_dis(PIN_USB_DET);
    if (rtc_gpio_get_level(PIN_USB_DET) != 0) {
        s_ds_rtc.active = 0;
        s_ds_rtc.hold_image = 0;
        sticky_release_sleep_holds();
        esp_restart();
    }
    esp_sleep_enable_ext0_wakeup(PIN_USB_DET, 1);
    esp_sleep_enable_timer_wakeup(timer_us);
    esp_deep_sleep_start();
    return true;
}

void sticky_enter_deep_sleep_clock(int16_t offset_min, bool is_24h, bool pause_charge,
                                   const sticky_clock_snap_t *snap, uint16_t ticks_since_clean,
                                   int current_sec)
{
    (void)sticky_enter_deep_sleep_clock_ex(offset_min, is_24h, pause_charge, snap, ticks_since_clean, current_sec, 0);
}


static bool s_ds_mode_loaded = false;
static uint8_t s_ds_mode_val = 0;

uint8_t sticky_get_ds_mode(void)
{
    if (!s_ds_mode_loaded) {
        nvs_handle_t h = 0;
        esp_err_t err = nvs_open("sticky_cfg", NVS_READONLY, &h);
        if (err != ESP_ERR_NVS_NOT_INITIALIZED) s_ds_mode_loaded = true;
        if (err == ESP_OK) {
            uint8_t v = 0;
            if (nvs_get_u8(h, "ds_mode", &v) == ESP_OK && v <= 2) {
                s_ds_mode_val = v;
            }
            nvs_close(h);
        }
    }
    return s_ds_mode_val;
}

void sticky_set_ds_mode(uint8_t mode)
{
    if (mode > 2) mode = 0;
    s_ds_mode_loaded = true;
    s_ds_mode_val = mode;
    nvs_handle_t h = 0;
    if (nvs_open("sticky_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "ds_mode", mode);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint8_t sticky_cycle_ds_mode(void)
{
    uint8_t next = (uint8_t)((sticky_get_ds_mode() + 1u) % 3u);
    sticky_set_ds_mode(next);
    return next;
}

const char *sticky_ds_mode_label(uint8_t mode)
{
    switch (mode) {
    case 1: return "僅淺睡(不斷線)";
    case 2: return "積極(3分後深眠)";
    default: return "混合(23-07深眠)";
    }
}

static bool s_ds_cad_loaded = false;
static uint8_t s_ds_cad_val = 0;

uint8_t sticky_get_ds_clock_cadence(void)
{
    if (!s_ds_cad_loaded) {
        nvs_handle_t h = 0;
        esp_err_t err = nvs_open("sticky_cfg", NVS_READONLY, &h);
        if (err != ESP_ERR_NVS_NOT_INITIALIZED) s_ds_cad_loaded = true;
        if (err == ESP_OK) {
            uint8_t v = 0;
            if (nvs_get_u8(h, "ds_cadence", &v) == ESP_OK && v <= 1) s_ds_cad_val = v;
            nvs_close(h);
        }
    }
    return s_ds_cad_val;
}

void sticky_set_ds_clock_cadence(uint8_t cadence)
{
    if (cadence > 1) cadence = 0;
    s_ds_cad_loaded = true;
    s_ds_cad_val = cadence;
    nvs_handle_t h = 0;
    if (nvs_open("sticky_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "ds_cadence", cadence);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint8_t sticky_cycle_ds_clock_cadence(void)
{
    uint8_t next = (uint8_t)((sticky_get_ds_clock_cadence() + 1u) % 2u);
    sticky_set_ds_clock_cadence(next);
    return next;
}

const char *sticky_ds_clock_cadence_label(uint8_t cadence)
{
    return (cadence == 1) ? "白天每分" : "每小時(省電)";
}

static bool s_ds_sync_loaded = false;
static uint8_t s_ds_sync_val = 0;

uint8_t sticky_get_ds_sync_mode(void)
{
    if (!s_ds_sync_loaded) {
        nvs_handle_t h = 0;
        esp_err_t err = nvs_open("sticky_cfg", NVS_READONLY, &h);
        if (err != ESP_ERR_NVS_NOT_INITIALIZED) s_ds_sync_loaded = true;
        if (err == ESP_OK) {
            uint8_t v = 0;
            if (nvs_get_u8(h, "ds_sync_mode", &v) == ESP_OK && v <= 1) s_ds_sync_val = v;
            nvs_close(h);
        }
    }
    return s_ds_sync_val;
}

void sticky_set_ds_sync_mode(uint8_t mode)
{
    if (mode > 1) mode = 0;
    s_ds_sync_loaded = true;
    s_ds_sync_val = mode;
    nvs_handle_t h = 0;
    if (nvs_open("sticky_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "ds_sync_mode", mode);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint8_t sticky_cycle_ds_sync_mode(void)
{
    uint8_t next = (uint8_t)((sticky_get_ds_sync_mode() + 1u) % 2u);
    sticky_set_ds_sync_mode(next);
    return next;
}

const char *sticky_ds_sync_mode_label(uint8_t mode)
{
    return (mode == 1) ? "定時收推播" : "關閉(最省電)";
}

static bool s_usb_t_off_loaded = false;
static int16_t s_usb_t_off_x10 = 20;

float sticky_get_usb_temp_offset_c(void)
{
    if (!s_usb_t_off_loaded) {
        nvs_handle_t h = 0;
        esp_err_t err = nvs_open("sticky_cfg", NVS_READONLY, &h);
        if (err != ESP_ERR_NVS_NOT_INITIALIZED) s_usb_t_off_loaded = true;
        if (err == ESP_OK) {
            int16_t v = 20;
            if (nvs_get_i16(h, "usb_t_off_x10", &v) == ESP_OK && v >= 0 && v <= 50) {
                s_usb_t_off_x10 = v;
            }
            nvs_close(h);
        }
    }
    return (float)s_usb_t_off_x10 / 10.0f;
}

void sticky_set_usb_temp_offset_c(float offset_c)
{
    if (!isfinite(offset_c)) offset_c = 2.0f;
    if (offset_c < 0.0f) offset_c = 0.0f;
    if (offset_c > 5.0f) offset_c = 5.0f;
    int16_t x10 = (int16_t)(offset_c * 10.0f + 0.5f);
    if (x10 < 0) x10 = 0;
    if (x10 > 50) x10 = 50;
    s_usb_t_off_loaded = true;
    s_usb_t_off_x10 = x10;
    nvs_handle_t h = 0;
    if (nvs_open("sticky_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i16(h, "usb_t_off_x10", x10);
        nvs_commit(h);
        nvs_close(h);
    }
}


static bool s_ds_style_loaded = false;
static uint8_t s_ds_style_val = 0;

uint8_t sticky_get_ds_style(void)
{
    if (!s_ds_style_loaded) {
        nvs_handle_t h = 0;
        esp_err_t err = nvs_open("sticky_cfg", NVS_READONLY, &h);
        if (err != ESP_ERR_NVS_NOT_INITIALIZED) s_ds_style_loaded = true;
        if (err == ESP_OK) {
            uint8_t v = 0;
            if (nvs_get_u8(h, "ds_style", &v) == ESP_OK && v <= 3) s_ds_style_val = v;
            nvs_close(h);
        }
    }
    return s_ds_style_val;
}

void sticky_set_ds_style(uint8_t style)
{
    if (style > 3) style = 0;
    s_ds_style_loaded = true;
    s_ds_style_val = style;
    nvs_handle_t h = 0;
    if (nvs_open("sticky_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "ds_style", style);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint8_t sticky_cycle_ds_style(void)
{
    uint8_t next = (uint8_t)((sticky_get_ds_style() + 1u) % 4u);
    sticky_set_ds_style(next);
    return next;
}

const char *sticky_ds_style_label(uint8_t style)
{
    switch (style) {
    case 1:  return "行事曆";
    case 2:  return "相框時鐘";
    case 3:  return "相簿照片";
    default: return "休眠時鐘";
    }
}
