#pragma once
/* Asynchronous SD Card I/O Worker for Muse Sticky.
 * Keeps opendir()/file copy/sync operations off ui_task to prevent touch/display stalls,
 * and provides quiesce/resume handshake before deep-sleep SD unmount.
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void muse_sd_worker_init(void);
void muse_sd_worker_post_sync(bool force);
void muse_sd_worker_quiesce(uint32_t timeout_ms);
void muse_sd_worker_resume(void);

#ifdef __cplusplus
}
#endif
