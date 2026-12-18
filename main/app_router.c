#include "app_router.h"

#include <stddef.h>

static app_entry_t s_entries[APP_COUNT];
static bool s_registered[APP_COUNT];
static app_id_t s_current = APP_COUNT;
static bool s_open_in_progress;

static bool id_valid(app_id_t id)
{
    return (unsigned)id < APP_COUNT;
}

bool app_register(app_id_t id, const app_entry_t *entry)
{
    if (!id_valid(id) || entry == NULL || s_registered[id]) {
        return false;
    }
    if (entry->name == NULL || entry->name[0] == '\0') {
        return false;
    }
    if (entry->show == NULL) {
        return false;
    }
    if (!entry->overlay && entry->hide == NULL) {
        return false;
    }

    s_entries[id] = *entry;
    s_registered[id] = true;
    return true;
}

bool app_open(app_id_t id)
{
    const app_entry_t *entry;

    if (s_open_in_progress || !id_valid(id) || !s_registered[id]) {
        return false;
    }
    if (id == s_current) {
        return true;
    }

    entry = &s_entries[id];
    s_open_in_progress = true;

    if (entry->prepare != NULL && !entry->prepare()) {
        s_open_in_progress = false;
        return false;
    }

    if (entry->overlay) {
        entry->show();
        s_open_in_progress = false;
        return true;
    }

    if (s_current != APP_COUNT) {
        s_entries[s_current].hide();
    }
    s_current = id;
    entry->show();
    s_open_in_progress = false;
    return true;
}

app_id_t app_current(void)
{
    return s_current;
}

const char *app_name(app_id_t id)
{
    if (!id_valid(id) || !s_registered[id]) {
        return NULL;
    }
    return s_entries[id].name;
}
