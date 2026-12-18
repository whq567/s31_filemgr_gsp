#include "apps.h"
#include "pet.h"
#include "home.h"
#include "music_ui.h"
#include "video_ui.h"
#include "filemgr.h"
#include "settings.h"
#include <assert.h>
#include <stdio.h>

static bool ready;
static app_id_t shown = APP_COUNT, overlay = APP_COUNT;
bool pet_prepare(void) { return ready; }

#define PAGE(id, show, hide) \
    void show(void) { assert(shown == APP_COUNT && app_current() == id); shown = id; } \
    void hide(void) { assert(shown == id && app_current() == id); shown = APP_COUNT; }
PAGE(APP_HOME, home_show, home_hide)
PAGE(APP_FILES, filemgr_show, filemgr_hide)
PAGE(APP_MUSIC, music_ui_show, music_ui_hide)
PAGE(APP_VIDEO, video_ui_show, video_ui_hide)
PAGE(APP_PET, pet_open, pet_hide)
void settings_open_system(void) { overlay = APP_SETTINGS; }
void settings_open_wifi(void) { overlay = APP_WIFI; }
void settings_open_bt(void) { overlay = APP_BT; }
void settings_open_bt_audio(void) { overlay = APP_BT_AUDIO; }
void settings_open_panel(void) { overlay = APP_QUICK; }
void home_show_about(void) { overlay = APP_ABOUT; }

int main(void)
{
    assert(apps_start() && shown == APP_HOME);
    assert(!app_open(APP_PET) && shown == APP_HOME);
    ready = true;
    const app_id_t destinations[] = {APP_VIDEO, APP_FILES, APP_MUSIC};
    for (unsigned i = 0; i < 3; i++) {
        assert(app_open(APP_PET) && shown == APP_PET);
        assert(app_open(destinations[i]) && shown == destinations[i]);
        for (app_id_t id = APP_SETTINGS; id < APP_COUNT; id++) {
            assert(app_open(id) && overlay == id);
            assert(shown == destinations[i] && app_current() == shown);
        }
        assert(app_open(APP_HOME) && shown == APP_HOME);
    }
    puts("built-in app bindings OK");
}
