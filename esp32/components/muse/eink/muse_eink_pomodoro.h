#pragma once
/* Muse Native Pomodoro Focus Timer App for Seeed reTerminal Sticky
 * (25m Focus / 5m Short Break / 15m Long Break + ring progress + NVS daily count).
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void pomodoro_open(void);
void pomodoro_close(void);
bool pomodoro_is_open(void);
bool pomodoro_is_running(void);
void pomodoro_screen(Screen &screen);
bool pomodoro_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool pomodoro_tick(void);

}  // namespace muse_eink
