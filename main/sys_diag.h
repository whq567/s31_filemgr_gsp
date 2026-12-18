#pragma once
#include <stdbool.h>
typedef enum {
    DIAG_BOOT, DIAG_STABLE, DIAG_BT_FAILURE, DIAG_PROMPT_FALLBACK, DIAG_NVS_ERROR,
    DIAG_VIDEO_ERROR, DIAG_COUNT
} diag_event_t;
void diag_boot(const char *reason, bool fault);
void diag_start(void);
void diag_tick(void);
bool diag_safe(void);
void diag_event(diag_event_t event, int detail);
const char *diag_reset(void);
const char *diag_status(void);
