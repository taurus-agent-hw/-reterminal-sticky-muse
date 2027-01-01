#pragma once
/* Muse Native Traditional Chinese Weather App for Seeed reTerminal Sticky
 * (Open-Meteo HTTPS live weather + 3-day forecast + on-board SHT40 indoor temp/RH).
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void weather_open(void);
void weather_close(void);
bool weather_is_open(void);
void weather_screen(Screen &screen);
bool weather_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool weather_tick(void);
void weather_flush_pending_saves(void);
bool weather_get_summary(char *out, size_t cap);
void weather_get_coords(double *lat, double *lon);

}  // namespace muse_eink
