#pragma once

// Shared Smart 90% Automatic Battery Care (BQ25616 GPIO39 EN_BAT_CHGn, active LOW = charge, HIGH = pause)
// Used consistently across ota_0 and ota_1 so USB-docked devices always protect the LiPo cell.

#ifdef ARDUINO
#include <Arduino.h>
#endif
#if defined(ESP_PLATFORM)
#include "driver/gpio.h"
#endif
#include <cmath>
#include <cstdint>

namespace sticky_board { static constexpr int kPinChgEn = 39; }  // reTerminal Sticky BQ25616 EN_BAT_CHGn (active LOW)

namespace sticky_battery_care {

struct State {
  bool chgPausedByCare = false;
  bool chgBoost100Once = false;
  bool sawPortableDischarge = false;
  uint32_t lastFull100Epoch = 0;
  uint32_t dockedAt100Epoch = 0;
  bool thermalPaused = false;
};

inline void applyChargeEnablePin(bool pauseCharge) {
#if defined(ESP_PLATFORM)
  const auto pin = static_cast<gpio_num_t>(sticky_board::kPinChgEn);
  gpio_set_direction(pin, GPIO_MODE_OUTPUT);
  gpio_set_level(pin, pauseCharge ? 1 : 0);
#elif defined(ARDUINO)
  pinMode(sticky_board::kPinChgEn, OUTPUT);
  digitalWrite(sticky_board::kPinChgEn, pauseCharge ? HIGH : LOW);
#else
  (void)pauseCharge;
#endif
}

// Cross-framework Smart 90% Battery Care + 40C/36C Thermal Hysteresis (ota_0 / ota_1 / ota_2 / host tests).
inline void update(State& st, bool usbAttached, bool hasPct, uint16_t pct, float tempC, uint32_t nowEp, bool fcChargeDone = false) {
  if (!usbAttached) {
    if (hasPct && pct <= 60u) {
      st.sawPortableDischarge = true;
    }
    st.chgPausedByCare = false;
    st.thermalPaused = false;
    st.dockedAt100Epoch = 0;
    applyChargeEnablePin(false);
    return;
  }

  // Thermal safety guard: >= 40C pauses charging until strictly < 36C regardless of battery SoC.
  if (!std::isnan(tempC)) {
    if (tempC >= 40.0f) {
      st.thermalPaused = true;
      st.chgPausedByCare = true;
      applyChargeEnablePin(true);
      return;
    }
    if (st.thermalPaused) {
      if (tempC >= 36.0f) {
        st.chgPausedByCare = true;
        applyChargeEnablePin(true);
        return;
      }
      st.thermalPaused = false;
      if (hasPct && pct < 90u) {
        st.chgPausedByCare = false;
      }
    }
  } else if (st.thermalPaused) {
    /* Fail-closed: keep charging paused while temperature sensor is NaN. */
    st.chgPausedByCare = true;
    applyChargeEnablePin(true);
    return;
  }

  // Auto one-time 100% top-up after portable use (<60%) or 30-day gauge calibration
  if (st.sawPortableDischarge) {
    st.sawPortableDischarge = false;
    st.chgBoost100Once = true;
    st.dockedAt100Epoch = 0;
  } else if (nowEp > 0 && st.lastFull100Epoch > 0 &&
             nowEp > st.lastFull100Epoch && (nowEp - st.lastFull100Epoch) >= (30UL * 86400UL)) {
    st.chgBoost100Once = true;
    st.dockedAt100Epoch = 0;
  }

  if (!hasPct) {
    applyChargeEnablePin(false);
    return;
  }

  if (st.chgBoost100Once) {
    if (fcChargeDone || pct >= 99u) {
      if (nowEp > 0) {
        st.lastFull100Epoch = nowEp;
        if (st.dockedAt100Epoch == 0) st.dockedAt100Epoch = nowEp;
        if (nowEp >= st.dockedAt100Epoch && (nowEp - st.dockedAt100Epoch) >= (6UL * 3600UL)) {
          st.chgBoost100Once = false;
          st.chgPausedByCare = true;
        }
      } else {
        st.chgBoost100Once = false;
        st.chgPausedByCare = true;
      }
    } else {
      st.chgPausedByCare = false;
    }
  } else {
    if (pct >= 90u) {
      st.chgPausedByCare = true;
    } else if (pct <= 82u) {
      st.chgPausedByCare = false;
    }
  }

  applyChargeEnablePin(st.chgPausedByCare);
}

inline bool isCriticalBattery(bool hasPct, uint16_t pct, bool usbAttached) {
  return hasPct && !usbAttached && pct <= 4u;
}


static constexpr uint8_t kMinBatteryPctForFlash = 30u;

// R119 (H3/H4): Unified SSOT power safety check for OTA flashing across all 3 slots.
// Fails closed when fuel gauge reading is unavailable unless VBUS USB power is confirmed.
inline bool isPowerSafeForFlash(bool usbPresent, bool hasBatteryReading, float batteryPct) {
  if (usbPresent) return true;
  if (!hasBatteryReading || batteryPct < 0.0f) return false;
  return batteryPct >= static_cast<float>(kMinBatteryPctForFlash);
}

}  // namespace sticky_battery_care
