#pragma once

/* Shared BQ27220 fuel-gauge constants and decoupled validation helpers
 * usable across both C (ESP-IDF board layer) and C++ (UI / CrossPlay / Arduino).
 * Decouples SOC/voltage validity from current-register reads so a momentary
 * 0x0C NACK never drops a valid battery percentage down to -1%.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STICKY_BQ27220_ADDR             0x55u
#define STICKY_BQ27220_REG_TEMP         0x06u
#define STICKY_BQ27220_REG_VOLTAGE      0x08u
#define STICKY_BQ27220_REG_BATT_STATUS  0x0Au
#define STICKY_BQ27220_REG_CURRENT      0x0Cu
#define STICKY_BQ27220_REG_SOC          0x2Cu

#define STICKY_BQ27220_MV_MIN           2500u
#define STICKY_BQ27220_MV_MAX           5000u
#define STICKY_BQ27220_SOC_MAX          100u
#define STICKY_BQ27220_TEMP_MIN_DK      2532u   /* -20.0 C (0.1 K) */
#define STICKY_BQ27220_TEMP_MAX_DK      3582u   /* +85.0 C (0.1 K) */

static inline uint16_t sticky_bq27220_le16(const uint8_t data[2])
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static inline bool sticky_bq27220_valid_mv(uint16_t mv)
{
    return mv >= STICKY_BQ27220_MV_MIN && mv <= STICKY_BQ27220_MV_MAX;
}

static inline bool sticky_bq27220_valid_soc(uint16_t soc)
{
    return soc <= STICKY_BQ27220_SOC_MAX;
}

static inline bool sticky_bq27220_valid_temp_dk(uint16_t dk)
{
    return dk >= STICKY_BQ27220_TEMP_MIN_DK && dk <= STICKY_BQ27220_TEMP_MAX_DK;
}

#ifdef __cplusplus
}
#endif
