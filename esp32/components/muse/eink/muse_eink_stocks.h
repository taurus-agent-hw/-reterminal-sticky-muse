#pragma once
/* Muse Native Traditional Chinese Taiwan/US Stocks Watchlist App
 * for Seeed reTerminal Sticky (FreeInk E-Ink + Wi-Fi HTTPS + On-Device Ticker Editor).
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void stocks_open(void);
void stocks_close(void);
bool stocks_is_open(void);
void stocks_screen(Screen &screen);
bool stocks_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool stocks_tick(void);
bool stocks_has_finnhub_key(void);

}  // namespace muse_eink
