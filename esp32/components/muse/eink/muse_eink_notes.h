#pragma once
/* Muse Native Sticky Notes & Finger Sketchpad App for Seeed reTerminal Sticky
 * (4 NVS-persisted slots, finger-drawing canvas + quick TC reminder stamps).
 */
#include "muse_eink_priv.h"

namespace muse_eink {

void notes_open(void);
void notes_close(void);
bool notes_is_open(void);
void notes_screen(Screen &screen);
bool notes_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool notes_tick(void);
bool notes_in_handwriting(void);

}  // namespace muse_eink
