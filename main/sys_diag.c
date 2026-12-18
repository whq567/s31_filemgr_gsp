#include "sys_diag.h"
#include "boot_guard.h"
#include "diag_store.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdatomic.h>

static RTC_NOINIT_ATTR boot_guard_t guard;
static unsigned failures;
static const char *reset_name;
static QueueHandle_t events;
static atomic_uint lost;
static atomic_int state;
static const char *const names[DIAG_COUNT] = {
    "boot", "stable", "bt_failure", "prompt_fallback", "nvs_error", "video_error"
};
typedef struct { unsigned seconds; diag_event_t type; int detail; } record_t;

void diag_boot(const char *reason, bool fault)
{
    reset_name = reason;
    failures = boot_enter(&guard, fault);
    if (diag_safe()) ESP_LOGW("diag", "Recovery boot after %u early faults", failures);
}

bool diag_safe(void) { return failures >= 3; }
const char *diag_reset(void) { return reset_name; }
const char *diag_status(void)
{
    switch (atomic_load(&state)) {
    case 1: return "TF 已写入";
    case 2: return "TF 写入失败";
    default: return "仅串口";
    }
}

void diag_event(diag_event_t type, int detail)
{
    if ((unsigned)type >= DIAG_COUNT) return;
    record_t r = {(unsigned)(esp_timer_get_time()/1000000), type, detail};
    ESP_LOGI("diag", "%s %d", names[type], detail);
    if (!events || xQueueSend(events, &r, 0) != pdTRUE) ++lost;
}

static void writer(void *arg)
{
    (void)arg;
    record_t r;
    while (xQueueReceive(events, &r, portMAX_DELAY) == pdTRUE) {
        char line[256];
        snprintf(line, sizeof(line),
            "t=%us fw=%.32s reset=%s early=%u safe=%d event=%s detail=%d ram=%u psram=%u lost=%u\n",
            r.seconds, esp_app_get_description()->version, reset_name, failures, diag_safe(),
            names[r.type], r.detail, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)lost);
        mkdir("/sdcard/diagnostics", 0755);
        bool ok = diag_append("/sdcard/diagnostics/system.log",
                              "/sdcard/diagnostics/system.old", line);
        state = ok ? 1 : 2;
        if (!ok) ++lost;
    }
    vTaskDelete(NULL);
}

void diag_start(void)
{
    events = xQueueCreate(12, sizeof(record_t));
    if (events && xTaskCreate(writer, "diag", 4096, NULL, 2, NULL) != pdPASS) {
        vQueueDelete(events);
        events = NULL;
    }
    diag_event(DIAG_BOOT, failures);
}

void diag_tick(void)
{
    static bool done;
    if (!done && esp_timer_get_time() >= 60000000) {
        done = true;
        boot_stable(&guard);
        diag_event(DIAG_STABLE, 0);
    }
}
