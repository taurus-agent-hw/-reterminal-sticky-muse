#pragma once
/* Taurus Sticky v2.9.29 Gboard-style Zhuyin + Handwriting + Muse Text Chat UI. */
#include "muse_eink_priv.h"

namespace muse_eink {

void taurus_chat_open(void);
void taurus_chat_open_reader(void);
void taurus_chat_close(void);
bool taurus_chat_is_open(void);
bool taurus_chat_in_handwriting(void);
bool taurus_chat_want_hold_tick(void);

/* Draw the full 480x800 portrait Chat + Taurus Keyboard / Handwriting screen. */
void taurus_chat_screen(Screen &screen, const char *muse_state, const char *muse_caption, bool thinking);
void taurus_chat_init_ext_sync(void);
void taurus_chat_apply_ext_queue_on_ui(void);
int taurus_chat_unread_count(void);
void taurus_chat_clear_unread(void);

/* Handle raw touch press / move / release while chat is open. */
bool taurus_chat_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);

/* Periodic tick (checks 650 ms handwriting idle recognition & cloud results). */
void taurus_chat_flush_dirty_if_due(void);
void taurus_chat_flush_dirty_now(void);
bool taurus_chat_tick(void);
/* Physical Up/Down button navigation in reader & history. */
bool taurus_chat_handle_key(bool is_up);
bool taurus_chat_has_active_push(void);

}  // namespace muse_eink
