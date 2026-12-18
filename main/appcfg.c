/*
 * 共享设置持久化
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "appcfg.h"

static const char *TAG = "appcfg";

#define CFG_DIR       "/sdcard/config"
#define CFG_FILE      CFG_DIR "/settings.txt"
#define OLD_VIDEO_CFG CFG_DIR "/video.txt"

typedef struct {
    const char *key;
    char val[320];
} kv_t;

#define KV_MAX 8
static kv_t s_kv[KV_MAX] = {
    {"brightness",     "80"},
    {"volume",         "100"},
    {"music_loop",     "0"},
    {"video_max_h",    "480"},
    {"video_fit",      "0"},
    {"video_loop",     "0"},
    {"last_music",     ""},
    {"last_music_pos", "0"},
};

static kv_t *kv_find(const char *key)
{
    for (int i = 0; i < KV_MAX; i++) {
        if (strcmp(s_kv[i].key, key) == 0) {
            return &s_kv[i];
        }
    }
    return NULL;
}

static void trim_eol(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = 0;
    }
}

static void save_all(void)
{
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(CFG_FILE, "w");
    if (!f) {
        ESP_LOGW(TAG, "无法写 %s", CFG_FILE);
        return;
    }
    for (int i = 0; i < KV_MAX; i++) {
        fprintf(f, "%s=%s\n", s_kv[i].key, s_kv[i].val);
    }
    fclose(f);
}

static bool read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim_eol(line);
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        kv_t *kv = kv_find(line);
        if (!kv && strcmp(line, "music_volume") == 0) {
            kv = kv_find("volume");   /* 旧配置迁移：音乐音量 → 全局音量 */
        }
        if (kv) {
            snprintf(kv->val, sizeof(kv->val), "%s", eq + 1);
        }
    }
    fclose(f);
    return true;
}

void appcfg_init(void)
{
    mkdir(CFG_DIR, 0777);
    bool existed = read_file(CFG_FILE);

    if (!existed) {
        /* 从旧版 video.txt 迁移分辨率上限 */
        FILE *f = fopen(OLD_VIDEO_CFG, "r");
        if (f) {
            char line[64];
            int v = 0;
            if (fgets(line, sizeof(line), f) &&
                sscanf(line, "max_h=%d", &v) == 1 &&
                (v == 240 || v == 360 || v == 480 || v == 720)) {
                kv_t *kv = kv_find("video_max_h");
                if (kv) {
                    snprintf(kv->val, sizeof(kv->val), "%d", v);
                }
            }
            fclose(f);
        }
        save_all();   /* 首次生成 settings.txt */
    }
    appcfg_log_all();
}

int appcfg_get_int(const char *key, int def)
{
    kv_t *kv = kv_find(key);
    if (!kv || kv->val[0] == 0) {
        return def;
    }
    return atoi(kv->val);
}

const char *appcfg_get_str(const char *key, const char *def)
{
    kv_t *kv = kv_find(key);
    if (!kv || kv->val[0] == 0) {
        return def ? def : "";
    }
    return kv->val;
}

void appcfg_set_int(const char *key, int value)
{
    kv_t *kv = kv_find(key);
    if (!kv) {
        ESP_LOGW(TAG, "未知配置项: %s", key);
        return;
    }
    snprintf(kv->val, sizeof(kv->val), "%d", value);
    save_all();
    ESP_LOGI(TAG, "保存设置: %s=%d", key, value);
}

void appcfg_set_str(const char *key, const char *value)
{
    kv_t *kv = kv_find(key);
    if (!kv) {
        ESP_LOGW(TAG, "未知配置项: %s", key);
        return;
    }
    snprintf(kv->val, sizeof(kv->val), "%s", value ? value : "");
    save_all();
    ESP_LOGI(TAG, "保存设置: %s=%s", key, value ? value : "");
}

void appcfg_set_last_music(const char *path, int pos_ms)
{
    kv_t *kp = kv_find("last_music");
    kv_t *ki = kv_find("last_music_pos");
    if (!kp || !ki) {
        return;
    }
    snprintf(kp->val, sizeof(kp->val), "%s", path ? path : "");
    snprintf(ki->val, sizeof(ki->val), "%d", pos_ms > 0 ? pos_ms : 0);
    save_all();
    ESP_LOGI(TAG, "保存播放记录: %s @ %d ms", path ? path : "", pos_ms);
}

void appcfg_log_all(void)
{
    ESP_LOGI(TAG, "当前配置: brightness=%s volume=%s music_loop=%s "
                  "video_max_h=%s video_fit=%s video_loop=%s last_music=%s@%sms",
             appcfg_get_str("brightness", "80"),
             appcfg_get_str("volume", "100"),
             appcfg_get_str("music_loop", "0"),
             appcfg_get_str("video_max_h", "480"),
             appcfg_get_str("video_fit", "0"),
             appcfg_get_str("video_loop", "0"),
             appcfg_get_str("last_music", ""),
             appcfg_get_str("last_music_pos", "0"));
}
