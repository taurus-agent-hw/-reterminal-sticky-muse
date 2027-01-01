#pragma once
/* Muse Native Traditional Chinese Home Assistant Appliance Control App
 * for Seeed reTerminal Sticky (ESP32-S3, 480x800 / 800x480 FreeInk E-Ink).
 *
 * Plan A: Direct LAN HTTP REST API to Raspberry Pi Home Assistant.
 * Dynamically allocates PSRAM/HTTP buffers on open and unloads all resources on close.
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void ha_open(void);
void ha_close(void);
bool ha_is_open(void);
void ha_screen(Screen &screen);
bool ha_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool ha_tick(void);
bool ha_has_token(void);

}  // namespace muse_eink
