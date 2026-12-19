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
static int music_stop_calls;
static int music_show_calls;
static bool video_music_stopped;
bool pet_prepare(void) { return ready; }

#define PAGE(id, show, hide) \
    void show(void) { assert(shown == APP_COUNT && app_current() == id); shown = id; } \
    void hide(void) { assert(shown == id && app_current() == id); shown = APP_COUNT; }
PAGE(APP_HOME, home_show, home_hide)
PAGE(APP_FILES, filemgr_show, filemgr_hide)
PAGE(APP_PET, pet_open, pet_hide)
PAGE(APP_BOOKS, books_show, books_hide)
PAGE(APP_GALLERY, gallery_show, gallery_hide)
PAGE(APP_TRANSFER, transfer_show, transfer_hide)

void music_ui_show(void)
{
    music_show_calls++;
    assert(shown == APP_COUNT && app_current() == APP_MUSIC);
    shown = APP_MUSIC;
}

void music_ui_hide(void)
{
    assert(shown == APP_MUSIC && app_current() == APP_MUSIC);
    shown = APP_COUNT;
}

void music_ui_stop_playback(void)
{
    assert(shown == APP_COUNT && app_current() == APP_VIDEO);
    music_stop_calls++;
    video_music_stopped = true;
}

void video_ui_show(void)
{
    assert(shown == APP_COUNT && app_current() == APP_VIDEO);
    assert(video_music_stopped);
    video_music_stopped = false;
    shown = APP_VIDEO;
}

void video_ui_hide(void)
{
    assert(shown == APP_VIDEO && app_current() == APP_VIDEO);
    shown = APP_COUNT;
}

void settings_open_system(void) { overlay = APP_SETTINGS; }
void settings_open_wifi(void) { overlay = APP_WIFI; }
void settings_open_bt(void) { overlay = APP_BT; }
void settings_open_bt_audio(void) { overlay = APP_BT_AUDIO; }
void settings_open_panel(void) { overlay = APP_QUICK; }
void home_show_about(void) { overlay = APP_ABOUT; }

static void test_video_entry_stops_music(void)
{
    const app_id_t origins[] = {APP_HOME, APP_FILES, APP_MUSIC, APP_PET, APP_BOOKS};
    for (unsigned i = 0; i < sizeof(origins) / sizeof(origins[0]); i++) {
        assert(app_open(origins[i]));
        int stops = music_stop_calls;
        int shows = music_show_calls;

        assert(app_open(APP_VIDEO) && shown == APP_VIDEO);
        assert(app_current() == APP_VIDEO);
        assert(music_stop_calls == stops + 1);
        assert(!video_music_stopped);

        // Opening the same foreground app again must not re-enter or stop music.
        assert(app_open(APP_VIDEO));
        assert(music_stop_calls == stops + 1);

        // Overlays do not re-enter video, stop music, or reopen the music app.
        for (app_id_t id = APP_SETTINGS; id < APP_COUNT; id++) {
            assert(app_open(id) && overlay == id);
            assert(app_current() == APP_VIDEO && shown == APP_VIDEO);
            assert(music_stop_calls == stops + 1);
            assert(music_show_calls == shows);
        }

        // Leaving video must not stop music again or actively restore it.
        assert(app_open(APP_HOME) && shown == APP_HOME);
        assert(music_stop_calls == stops + 1);
        assert(music_show_calls == shows);
    }

    int stops = music_stop_calls;
    assert(app_open(APP_MUSIC) && shown == APP_MUSIC);
    assert(music_stop_calls == stops);
    assert(app_open(APP_HOME) && shown == APP_HOME);
}

int main(void)
{
    assert(apps_start() && shown == APP_HOME);
    assert(!app_open(APP_PET) && shown == APP_HOME);
    ready = true;
    const app_id_t destinations[] = {APP_VIDEO, APP_FILES, APP_MUSIC, APP_BOOKS, APP_GALLERY, APP_TRANSFER};
    for (unsigned i = 0; i < sizeof(destinations)/sizeof(destinations[0]); i++) {
        assert(app_open(APP_PET) && shown == APP_PET);
        assert(app_open(destinations[i]) && shown == destinations[i]);
        for (app_id_t id = APP_SETTINGS; id < APP_COUNT; id++) {
            assert(app_open(id) && overlay == id);
            assert(shown == destinations[i] && app_current() == shown);
        }
        assert(app_open(APP_HOME) && shown == APP_HOME);
    }
    test_video_entry_stops_music();
    puts("built-in app bindings OK");
}
