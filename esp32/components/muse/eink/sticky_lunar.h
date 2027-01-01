#pragma once

// Compact offline Chinese Lunar Calendar engine (2023..2035, HKO / Purple Mountain Observatory almanac).
// Zero external dependencies, zero heap allocations; shared by ota_0, ota_1, and ota_2 Deep Sleep Calendar.

#include <cstdint>
#include <cstdio>

namespace sticky_lunar {

struct LunarDate {
  int year = 0;
  uint8_t month = 0;   // 1..12
  uint8_t day = 0;     // 1..30
  bool isLeap = false;
  bool valid = false;
};

namespace detail {

struct LunarYearEntry {
  uint16_t year;
  uint8_t cnyMonth;     // 1 or 2
  uint8_t cnyDay;       // Gregorian day of Lunar 1/1
  uint8_t leapMonth;    // 0 if none, else 1..12 (e.g. 6 = leap 6th month)
  uint16_t monthMask;   // bit i (0..12): 1 = 30 days, 0 = 29 days
};

// Astronomically verified UTC+8 New Moon table for 2023..2035 (leap months per HKO/CWA almanac).
static constexpr LunarYearEntry kYears[] = {
    {2023, 1, 22, 2, 0x15b2u},   // 384d, leap M2
    {2024, 2, 10, 0, 0x06d2u},   // 354d
    {2025, 1, 29, 6, 0x0ea5u},   // 384d, leap M6
    {2026, 2, 17, 0, 0x0725u},   // 354d
    {2027, 2, 6, 0, 0x064bu},    // 354d
    {2028, 1, 26, 5, 0x0c97u},   // 384d, leap M5
    {2029, 2, 13, 0, 0x0cabu},   // 355d
    {2030, 2, 3, 0, 0x055au},    // 354d
    {2031, 1, 23, 3, 0x0ad6u},   // 384d, leap M3
    {2032, 2, 11, 0, 0x0b69u},   // 355d
    {2033, 1, 31, 11, 0x1752u},  // 384d, leap M11
    {2034, 2, 19, 0, 0x0b52u},   // 354d
    {2035, 2, 8, 0, 0x0b25u},    // 354d
};
static constexpr int kYearCount = static_cast<int>(sizeof(kYears) / sizeof(kYears[0]));

inline int gregDaysInMonth(int y, int m) {
  static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 0;
  if (m == 2) {
    const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    return leap ? 29 : 28;
  }
  return kDays[m - 1];
}

inline int32_t gregToJdn(int y, int m, int d) {
  const int a = (14 - m) / 12;
  const int y2 = y + 4800 - a;
  const int m2 = m + 12 * a - 3;
  return d + (153 * m2 + 2) / 5 + 365 * y2 + y2 / 4 - y2 / 100 + y2 / 400 - 32045;
}

}  // namespace detail

inline LunarDate gregorianToLunar(int gYear, int gMonth, int gDay) {
  LunarDate out{};
  if (gYear < 2023 || gYear > 2036 || gMonth < 1 || gMonth > 12 ||
      gDay < 1 || gDay > detail::gregDaysInMonth(gYear, gMonth)) {
    return out;
  }
  // Table covers lunar years 2023..2035; lunar 2035 ends on 2036-01-27 (UTC+8).
  if (gYear == 2036 && (gMonth > 1 || gDay > 27)) {
    return out;
  }
  const int32_t targetJdn = detail::gregToJdn(gYear, gMonth, gDay);

  int idx = -1;
  for (int i = detail::kYearCount - 1; i >= 0; --i) {
    const auto& e = detail::kYears[i];
    const int32_t cnyJdn = detail::gregToJdn(e.year, e.cnyMonth, e.cnyDay);
    if (targetJdn >= cnyJdn) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return out;

  const auto& e = detail::kYears[idx];
  int32_t offset = targetJdn - detail::gregToJdn(e.year, e.cnyMonth, e.cnyDay);
  const int totalMonths = (e.leapMonth > 0) ? 13 : 12;

  int curMonth = 1;
  bool leapPending = false;
  for (int slot = 0; slot < totalMonths; ++slot) {
    const int mLen = ((e.monthMask >> slot) & 1u) ? 30 : 29;
    const bool thisIsLeap = leapPending;
    if (offset < mLen) {
      out.year = e.year;
      out.month = static_cast<uint8_t>(curMonth);
      out.day = static_cast<uint8_t>(offset + 1);
      out.isLeap = thisIsLeap;
      out.valid = true;
      return out;
    }
    offset -= mLen;
    if (!thisIsLeap && e.leapMonth > 0 && curMonth == e.leapMonth) {
      leapPending = true;
    } else {
      leapPending = false;
      ++curMonth;
    }
  }
  return out;
}

inline void formatLunarZh(const LunarDate& ld, char* out, size_t outSz) {
  if (!out || outSz == 0) return;
  if (!ld.valid || ld.month < 1 || ld.month > 12 || ld.day < 1 || ld.day > 30) {
    out[0] = '\0';
    return;
  }
  static constexpr const char* kMonths[12] = {
      "正", "二", "三", "四", "五", "六", "七", "八", "九", "十", "冬", "臘"};
  static constexpr const char* kDigits[11] = {
      "", "一", "二", "三", "四", "五", "六", "七", "八", "九", "十"};
  char dayStr[16];
  if (ld.day <= 10) {
    snprintf(dayStr, sizeof(dayStr), "初%s", kDigits[ld.day]);
  } else if (ld.day < 20) {
    snprintf(dayStr, sizeof(dayStr), "十%s", kDigits[ld.day - 10]);
  } else if (ld.day == 20) {
    snprintf(dayStr, sizeof(dayStr), "二十");
  } else if (ld.day < 30) {
    snprintf(dayStr, sizeof(dayStr), "廿%s", kDigits[ld.day - 20]);
  } else {
    snprintf(dayStr, sizeof(dayStr), "三十");
  }
  snprintf(out, outSz, "農曆%s%s月%s", ld.isLeap ? "閏" : "", kMonths[ld.month - 1], dayStr);
}

inline void formatLunarEn(const LunarDate& ld, char* out, size_t outSz) {
  if (!out || outSz == 0) return;
  if (!ld.valid || ld.month < 1 || ld.month > 12 || ld.day < 1 || ld.day > 30) {
    out[0] = '\0';
    return;
  }
  snprintf(out, outSz, "Lunar %s%u/%u", ld.isLeap ? "L" : "", static_cast<unsigned>(ld.month),
           static_cast<unsigned>(ld.day));
}

}  // namespace sticky_lunar
