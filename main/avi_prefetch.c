/*
 * MJPEG AVI 顺序异步预读实现
 *
 * 4 个 PSRAM 槽通过空闲/就绪队列轮转。后台任务每 20ms 的队列等待超时都会检查
 * close/stop，因此暂停、队列满、读错误和提前 close 都不会卡死。
 */

#include "avi_prefetch.h"
#include "perf_monitor.h"

#include <stdatomic.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#define AVI_PREFETCH_SLOT_COUNT      4
#define AVI_PREFETCH_SLOT_SIZE       (32u * 1024u)
#define AVI_PREFETCH_READ_CHUNK      (4u * 1024u)
#define AVI_PREFETCH_POLL_MS         20u
#define AVI_PREFETCH_TASK_STACK      4096u
#define AVI_PREFETCH_TASK_PRIO       4u
#define AVI_PREFETCH_TASK_NAME       "avi_pref"

struct avi_prefetch {
    FIL *fp;
    const volatile bool *stop;

    uint8_t *slots[AVI_PREFETCH_SLOT_COUNT];
    size_t slot_len[AVI_PREFETCH_SLOT_COUNT];

    QueueHandle_t free_q;
    QueueHandle_t ready_q;

    SemaphoreHandle_t api_mutex;     /* 保护 active_next / close_waiting */
    SemaphoreHandle_t next_done;     /* 最后一个 active next 已退出 */


    atomic_bool closing;             /* close 已开始 */
    atomic_bool producer_done;       /* 不会再有新块入 ready_q */
    atomic_bool finished;            /* next 已返回 0，之后直接返回 0 */

    int active_next;                 /* 已进入的 next 数量 */
    bool close_waiting;              /* close 正等待 active_next 归零 */

    bool held_valid;                 /* 上一次 next 返回的槽 */
    uint8_t held_slot;
};

static bool prefetch_aborting(const avi_prefetch_t *p)
{
    return atomic_load_explicit(&p->closing, memory_order_acquire) ||
           (p->stop != NULL && *p->stop);
}

static TickType_t prefetch_poll_ticks(void)
{
    TickType_t ticks = pdMS_TO_TICKS(AVI_PREFETCH_POLL_MS);
    return (ticks > 0) ? ticks : 1;
}

static void prefetch_return_slot(avi_prefetch_t *p, uint8_t slot)
{
    /* 槽数固定为 4，归还时队列不可能满。 */
    (void)xQueueSend(p->free_q, &slot, 0);
}

static void prefetch_worker(void *arg)
{
    avi_prefetch_t *p = (avi_prefetch_t *)arg;
    const TickType_t poll = prefetch_poll_ticks();

    for (;;) {
        if (prefetch_aborting(p)) {
            break;
        }

        uint8_t slot;
        if (xQueueReceive(p->free_q, &slot, poll) != pdTRUE) {
            continue;
        }
        if (prefetch_aborting(p)) {
            prefetch_return_slot(p, slot);
            break;
        }

        uint8_t *dst = p->slots[slot];
        size_t got = 0;
        bool eof = false;
        bool failed = false;

        /* 分小段读，close/stop 可以在块内尽快生效。 */
        while (got < AVI_PREFETCH_SLOT_SIZE) {
            if (prefetch_aborting(p)) {
                break;
            }

            size_t want = AVI_PREFETCH_SLOT_SIZE - got;
            if (want > AVI_PREFETCH_READ_CHUNK) {
                want = AVI_PREFETCH_READ_CHUNK;
            }

            UINT n = 0;
            FRESULT rc = f_read(p->fp, dst + got, want, &n);
            perf_media_read(n);
            got += n;
            if (rc != FR_OK || n < want) {
                failed = rc != FR_OK;
                eof = !failed;
                break;
            }
        }

        if (prefetch_aborting(p)) {
            prefetch_return_slot(p, slot);
            break;
        }

        if (got == 0) {
            prefetch_return_slot(p, slot);
            if (eof || failed) {
                break;
            }
            continue;
        }

        p->slot_len[slot] = got;

        bool sent = false;
        while (!prefetch_aborting(p)) {
            if (xQueueSend(p->ready_q, &slot, poll) == pdTRUE) {
                sent = true;
                break;
            }
        }
        if (!sent) {
            prefetch_return_slot(p, slot);
            break;
        }

        /* 已把最后一段（可能是尾部）交给读取者，下一次读会确认 EOF/错误。 */
        if (eof || failed) {
            break;
        }
    }

    /*
     * 先发布“不会再有新块”，再通知 close。ready_q 中可能仍有块，next 会先
     * 取完它们，只有在 ready_q 为空且 producer_done 可见时才返回 0。
     */
    atomic_store_explicit(&p->producer_done, true, memory_order_release);
    vTaskDelete(NULL); // producer_done is the final access to p.

}

static void prefetch_leave_next(avi_prefetch_t *p)
{
    bool notify_close = false;

    xSemaphoreTake(p->api_mutex, portMAX_DELAY);
    p->active_next--;
    if (p->active_next == 0 && p->close_waiting) {
        notify_close = true;
    }
    xSemaphoreGive(p->api_mutex);

    /*
     * 必须在释放 api_mutex 之后再通知，否则 close 可能在本次调用仍访问
     * api_mutex 时就开始释放对象。
     */
    if (notify_close) {
        (void)xSemaphoreGive(p->next_done);
    }
}

size_t avi_prefetch_next(avi_prefetch_t *p, const uint8_t **data)
{
    if (data != NULL) {
        *data = NULL;
    }
    if (p == NULL || data == NULL) {
        return 0;
    }

    bool entered = false;
    xSemaphoreTake(p->api_mutex, portMAX_DELAY);
    if (!atomic_load_explicit(&p->closing, memory_order_acquire) &&
        !atomic_load_explicit(&p->finished, memory_order_acquire)) {
        p->active_next++;
        entered = true;
    }
    xSemaphoreGive(p->api_mutex);
    if (!entered) {
        return 0;
    }

    /* 上一次 next 的指针从本次调用开始失效，先把槽还给生产者。 */
    if (p->held_valid) {
        uint8_t old = p->held_slot;
        p->held_valid = false;
        prefetch_return_slot(p, old);
    }

    for (;;) {
        if (prefetch_aborting(p)) {
            break;
        }

        uint8_t slot;
        BaseType_t got = xQueueReceive(p->ready_q, &slot, 0);

        if (got != pdTRUE) {
            if (atomic_load_explicit(&p->producer_done, memory_order_acquire)) {
                /*
                 * 生产者先入队末尾块再设置 producer_done。上面的超时接收可能
                 * 恰好发生在入队之前，因此看到 done 后再非阻塞确认一次队列，
                 * 避免丢掉文件尾部。
                 */
                got = xQueueReceive(p->ready_q, &slot, 0);
                if (got != pdTRUE) {
                    break;
                }
            } else {
                if (prefetch_aborting(p)) {
                    break;
                }
                got = xQueueReceive(p->ready_q, &slot, prefetch_poll_ticks());
                if (got != pdTRUE) {
                    continue;
                }
            }
        }

        if (prefetch_aborting(p)) {
            /* 取消优先于已经预取的数据。 */
            prefetch_return_slot(p, slot);
            break;
        }

        size_t n = p->slot_len[slot];
        if (n == 0) {
            /* 防御性处理：生产者不会把 0 字节槽放入 ready_q。 */
            prefetch_return_slot(p, slot);
            continue;
        }

        p->held_slot = slot;
        p->held_valid = true;
        *data = p->slots[slot];

        prefetch_leave_next(p);
        return n;
    }

    atomic_store_explicit(&p->finished, true, memory_order_release);
    prefetch_leave_next(p);
    return 0;
}

static void prefetch_free_resources(avi_prefetch_t *p)
{
    if (p == NULL) {
        return;
    }

    for (int i = 0; i < AVI_PREFETCH_SLOT_COUNT; i++) {
        if (p->slots[i] != NULL) {
            heap_caps_free(p->slots[i]);
        }
    }
    if (p->ready_q != NULL) {
        vQueueDelete(p->ready_q);
    }
    if (p->free_q != NULL) {
        vQueueDelete(p->free_q);
    }
    if (p->api_mutex != NULL) {
        vSemaphoreDelete(p->api_mutex);
    }
    if (p->next_done != NULL) {
        vSemaphoreDelete(p->next_done);
    }
    heap_caps_free(p);
}

avi_prefetch_t *avi_prefetch_start(FIL *fp, const volatile bool *stop)
{
    if (fp == NULL) {
        return NULL;
    }

    avi_prefetch_t *p = heap_caps_calloc(1, sizeof(*p),
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        return NULL;
    }

    p->fp = fp;
    p->stop = stop;
    atomic_init(&p->closing, false);
    atomic_init(&p->producer_done, false);
    atomic_init(&p->finished, false);

    /* 4 个独立 32KiB 槽，全部位于 PSRAM。 */
    for (int i = 0; i < AVI_PREFETCH_SLOT_COUNT; i++) {
        p->slots[i] = heap_caps_malloc(AVI_PREFETCH_SLOT_SIZE,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p->slots[i] == NULL) {
            goto fail;
        }
    }

    p->free_q = xQueueCreate(AVI_PREFETCH_SLOT_COUNT, sizeof(uint8_t));
    p->ready_q = xQueueCreate(AVI_PREFETCH_SLOT_COUNT, sizeof(uint8_t));
    p->api_mutex = xSemaphoreCreateMutex();
    p->next_done = xSemaphoreCreateBinary();

    if (p->free_q == NULL || p->ready_q == NULL ||
        p->api_mutex == NULL ||
        p->next_done == NULL) {
        goto fail;
    }

    for (uint8_t i = 0; i < AVI_PREFETCH_SLOT_COUNT; i++) {
        if (xQueueSend(p->free_q, &i, 0) != pdTRUE) {
            goto fail;
        }
    }

    /*
     * 任务创建是最后一步：失败时此前没有任何 fread，文件位置保持原样。
     * ESP-IDF 的 xTaskCreate 动态栈来自内部 RAM 的 FreeRTOS 堆。
     */
    if (xTaskCreate(prefetch_worker, AVI_PREFETCH_TASK_NAME,
                    AVI_PREFETCH_TASK_STACK, p, AVI_PREFETCH_TASK_PRIO,
                    NULL) != pdPASS) {
        goto fail;
    }

    return p;

fail:
    prefetch_free_resources(p);
    return NULL;
}

void avi_prefetch_close(avi_prefetch_t *p)
{
    if (p == NULL) {
        return;
    }

    bool wait_readers = false;
    xSemaphoreTake(p->api_mutex, portMAX_DELAY);
    atomic_store_explicit(&p->closing, true, memory_order_release);
    wait_readers = (p->active_next > 0);
    if (wait_readers) {
        p->close_waiting = true;
    }
    xSemaphoreGive(p->api_mutex);

    while (!atomic_load_explicit(&p->producer_done, memory_order_acquire)) {
        vTaskDelay(1);
    }

    if (wait_readers) {
        (void)xSemaphoreTake(p->next_done, portMAX_DELAY);
    }

    prefetch_free_resources(p);
}
