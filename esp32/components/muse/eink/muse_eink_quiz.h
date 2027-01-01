#pragma once
/* Muse Native Quiz Tool (quiz.op v2) for Seeed reTerminal Sticky
 * Offline CSV quiz bank on SD (/sdcard/muse/quiz/), single-page question+options,
 * vector stars, hint-on-first-miss, compressed result persistence.
 */
#include "muse_eink_priv.h"

struct cJSON;

namespace muse_eink {

void quiz_open(void);
void quiz_close(void);
bool quiz_is_open(void);
void quiz_screen(Screen &screen);
bool quiz_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us);
bool quiz_tick(void);

}  // namespace muse_eink

#ifdef __cplusplus
extern "C" {
#endif
cJSON *muse_eink_quiz_op_json(const char *action, cJSON *params, const char **err_code, const char **err_msg);
#ifdef __cplusplus
}
#endif
