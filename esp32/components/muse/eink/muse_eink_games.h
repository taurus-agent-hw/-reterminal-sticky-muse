#pragma once
/* Muse Native Traditional Chinese Mini-Games Hub (Plan B) +
 * Taurus CrossPlay Dual-Boot ota_2 Launcher (Plan A) for Seeed reTerminal Sticky.
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void games_open(void);
void games_close(void);
bool games_is_open(void);
void games_screen(Screen &screen);
bool games_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool games_tick(void);

}  // namespace muse_eink
