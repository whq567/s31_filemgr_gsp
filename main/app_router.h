#ifndef APP_ROUTER_H
#define APP_ROUTER_H

#include <stdbool.h>

/*
 * Small single-threaded application lifecycle router.
 *
 * Entries are copied into a static table. The name must be a constant string
 * that remains valid for the lifetime of the program. APP_COUNT denotes "no
 * foreground app" until the first non-overlay app is opened.
 *
 * A non-overlay open runs prepare (when present), hides the previous
 * foreground app, switches the foreground, then calls show. If prepare fails,
 * the previous foreground app remains active. Overlay opens only run
 * prepare/show and never change the foreground app.
 */
typedef enum {
    APP_HOME, APP_FILES, APP_MUSIC, APP_VIDEO, APP_PET, APP_BOOKS, APP_GALLERY, APP_TRANSFER,
    APP_SETTINGS, APP_WIFI, APP_BT, APP_ABOUT, APP_QUICK, APP_BT_AUDIO,
    APP_COUNT
} app_id_t;
typedef struct {
    const char *name;
    bool overlay;
    bool (*prepare)(void);
    void (*show)(void);
    void (*hide)(void);
} app_entry_t;

bool app_register(app_id_t id, const app_entry_t *entry);
bool app_open(app_id_t id);
app_id_t app_current(void);
const char *app_name(app_id_t id);

#endif
