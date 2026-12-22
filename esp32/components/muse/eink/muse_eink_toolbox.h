#pragma once
/* Muse Native Toolbox (App Hub) for Seeed reTerminal Sticky:
 * Unified launcher for Games, Taiwan/US Stocks, and CrossPlay E-Book (ota_2).
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void toolbox_open(void);
void toolbox_close(void);
bool toolbox_is_open(void);
void toolbox_screen(Screen &frame);
bool toolbox_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool toolbox_tick(void);
bool toolbox_handle_key(bool is_up);

/* Consumes CrossPlay -> Muse NVS pending launch (sticky_boot/lch_app == 0 -> opens Stocks). */
void toolbox_check_pending_launch(void);

}  // namespace muse_eink
