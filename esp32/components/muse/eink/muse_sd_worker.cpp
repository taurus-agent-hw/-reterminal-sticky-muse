#include "muse_sd_worker.h"
#include "muse_sticky_push.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <atomic>

namespace {

static const char *TAG = "muse.sd_worker";

struct SdJob {
    uint8_t type; /* 1 = sync_push_to_sd */
    bool force;
};

static QueueHandle_t s_q = nullptr;
static TaskHandle_t s_task = nullptr;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> s_paused{false};
static std::atomic<bool> s_busy{false};
static std::atomic<bool> s_sync_pending{false};

static void sd_worker_task(void *arg)
{
    (void)arg;
    SdJob job{};
    for (;;) {
        if (xQueueReceive(s_q, &job, pdMS_TO_TICKS(500)) != pdTRUE) {
            continue;
        }
        /* Dekker-style seq_cst barrier prevents quiesce() TOCTOU race across cores. */
        s_busy.store(true, std::memory_order_seq_cst);
        if (s_paused.load(std::memory_order_seq_cst)) {
            if (job.type == 1) s_sync_pending.store(false, std::memory_order_release);
            s_busy.store(false, std::memory_order_release);
            continue;
        }
        if (job.type == 1) {
            s_sync_pending.store(false, std::memory_order_release);
            sticky_push_sync_to_sd(job.force);
        }
        s_busy.store(false, std::memory_order_release);
    }
}

}  // namespace

extern "C" void muse_sd_worker_init(void)
{
    portENTER_CRITICAL(&s_init_mux);
    const bool already_up = (s_task != nullptr && s_q != nullptr);
    const bool q_busy = (s_q != nullptr);
    portEXIT_CRITICAL(&s_init_mux);
    if (already_up || q_busy) return;

    QueueHandle_t q = xQueueCreate(16, sizeof(SdJob));
    if (!q) return;

    bool won = false;
    portENTER_CRITICAL(&s_init_mux);
    if (!s_q) {
        s_q = q;
        won = true;
    }
    portEXIT_CRITICAL(&s_init_mux);
    if (!won) {
        vQueueDelete(q);
        return;
    }

    TaskHandle_t th = nullptr;
    if (xTaskCreatePinnedToCore(sd_worker_task, "sd_worker", 6144, nullptr, 2, &th, 0) == pdPASS) {
        portENTER_CRITICAL(&s_init_mux);
        s_task = th;
        portEXIT_CRITICAL(&s_init_mux);
        ESP_LOGI(TAG, "Async SD worker started (core 0, stack 6144)");
    } else {
        /* Roll back s_q so failed init never leaks the queue or blocks future retries */
        portENTER_CRITICAL(&s_init_mux);
        s_q = nullptr;
        portEXIT_CRITICAL(&s_init_mux);
        vQueueDelete(q);
        ESP_LOGW(TAG, "Failed to start async SD worker (queue freed)");
    }
}

extern "C" void muse_sd_worker_post_sync(bool force)
{
    if (s_paused.load(std::memory_order_acquire)) return;
    muse_sd_worker_init();
    if (!s_q || !s_task) {
        /* Fallback only if worker task could not be created */
        sticky_push_sync_to_sd(force);
        return;
    }
    if (!force && s_sync_pending.exchange(true, std::memory_order_acq_rel)) {
        return; /* Coalesce redundant periodic syncs */
    }
    SdJob job{1, force};
    if (xQueueSend(s_q, &job, 0) != pdTRUE) {
        s_sync_pending.store(false, std::memory_order_release);
    }
}

extern "C" void muse_sd_worker_quiesce(uint32_t timeout_ms)
{
    s_paused.store(true, std::memory_order_seq_cst);
    if (!s_task) return;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    while (s_busy.load(std::memory_order_seq_cst)) {
        if ((xTaskGetTickCount() - start) >= limit) {
            ESP_LOGW(TAG, "SD worker quiesce timed out after %u ms", (unsigned)timeout_ms);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

extern "C" void muse_sd_worker_resume(void)
{
    s_paused.store(false, std::memory_order_release);
}
#else
extern "C" void muse_sd_worker_init(void) {}
extern "C" void muse_sd_worker_post_sync(bool force) { (void)force; }
extern "C" void muse_sd_worker_quiesce(uint32_t timeout_ms) { (void)timeout_ms; }
extern "C" void muse_sd_worker_resume(void) {}
#endif
