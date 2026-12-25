#pragma once
/* Muse Native Guitar Tuner / Chord Coach / Photo-Clock Layout Preview App
 * for Seeed reTerminal Sticky (ESP32-S3, 480x800 / 800x480 FreeInk E-Ink).
 * Powered by Taurus R179-ported cores:
 *   - taurus/muse_guitar_core.h
 *   - taurus/muse_photo_clock_core.h
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void tuner_open(void);
void tuner_close(void);
bool tuner_is_open(void);
void tuner_screen(Screen &screen);
bool tuner_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool tuner_tick(void);

}  // namespace muse_eink
