#include "apps.h"
#include <stddef.h>
#include "filemgr.h"
#include "home.h"
#include "settings.h"
#include "music_ui.h"
#include "video_ui.h"
#include "pet.h"
#include "books.h"
#include "media_apps.h"

/* Every entry into the video app passes through app_open(); stop background
 * music before the video list can appear, but keep its saved resume point. */
static void video_app_show(void)
{
    music_ui_stop_playback();
    video_ui_show();
}

static const app_entry_t builtin[APP_COUNT] = {
    [APP_HOME]     = {"桌面", false, NULL, home_show, home_hide},
    [APP_FILES]    = {"文件管理", false, NULL, filemgr_show, filemgr_hide},
    [APP_MUSIC]    = {"音乐", false, NULL, music_ui_show, music_ui_hide},
    [APP_VIDEO]    = {"视频", false, NULL, video_app_show, video_ui_hide},
    [APP_PET]      = {"桌宠", false, pet_prepare, pet_open, pet_hide},
    [APP_BOOKS]    = {"图书", false, NULL, books_show, books_hide},
    [APP_GALLERY]  = {"相册", false, NULL, gallery_show, gallery_hide},
    [APP_TRANSFER] = {"无线传输", false, NULL, transfer_show, transfer_hide},
    [APP_SETTINGS] = {"设置", true, NULL, settings_open_system, NULL},
    [APP_WIFI]     = {"Wi-Fi", true, NULL, settings_open_wifi, NULL},
    [APP_BT]       = {"蓝牙", true, NULL, settings_open_bt, NULL},
    [APP_ABOUT]    = {"关于", true, NULL, home_show_about, NULL},
    [APP_QUICK]    = {"快捷设置", true, NULL, settings_open_panel, NULL},
    [APP_BT_AUDIO] = {"蓝牙输出", true, NULL, settings_open_bt_audio, NULL},
};

bool apps_start(void)
{
    for (int i = 0; i < APP_COUNT; ++i)
        if (!app_register((app_id_t)i, &builtin[i])) return false;
    return app_open(APP_HOME);
}
