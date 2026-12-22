#pragma once
/* Muse Native Minimalist Calendar + Lunar + Taiwan Holidays App (v2.9.18)
 * Also provides the frameless Deep-Sleep Calendar page renderer.
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void calendar_open(void);
void calendar_open_from_toolbox(void);
void calendar_close(void);
bool calendar_is_open(void);
void calendar_screen(Screen &screen);
bool calendar_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool calendar_tick(void);

/* Renders the minimalist Calendar body in the lower canvas (y >= 186) during Deep Sleep. */
void calendar_draw_sleep_body(int year, int month, int day, int wday, int batt_pct,
                              int16_t temp_x10 = INT16_MIN, int16_t rh_x10 = INT16_MIN);

}  // namespace muse_eink
