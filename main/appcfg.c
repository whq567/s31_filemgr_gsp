/*
 * 共享设置持久化
 *
 * 文件格式（v1，LF）：
 *   #APP_CFG v1\n
 *   key=value\n
 *   ...
 *   #CRC32=XXXXXXXX\n
 * CRC32 覆盖从版本头开始到校验行之前的全部原始字节。
 * 旧版无版本头文件仍按 key=value 兼容读取，并在初始化时升级为 v1。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "esp_log.h"
#include "esp_timer.h"
#include "appcfg.h"
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

static const char *TAG = "appcfg";

#ifndef APPCFG_DIR
#if defined(APPCFG_HOST_TEST)
#define APPCFG_DIR "build/appcfg_host_test/cfg"
#else
#define APPCFG_DIR "/sdcard/config"
#endif
#endif

#define CFG_DIR       APPCFG_DIR
#define CFG_FILE      CFG_DIR "/settings.txt"
#define CFG_TMP       CFG_DIR "/settings.txt.tmp"
#define CFG_BAK       CFG_DIR "/settings.txt.bak"
#define OLD_VIDEO_CFG CFG_DIR "/video.txt"

#define CFG_VERSION            1
#define CFG_HEADER_PREFIX      "#APP_CFG v"
#define CFG_HEADER_LINE        CFG_HEADER_PREFIX "1\n"
#define CFG_FOOTER_PREFIX      "#CRC32="
#define CFG_LINE_BUF           1024

#define CFG_WRITE_DELAY_MS     1000
#define CFG_WRITE_MAX_DELAY_MS 5000
#define CFG_RETRY_MIN_MS       2000
#define CFG_RETRY_MAX_MS       30000

#define KV_COUNT 12

typedef struct {
    const char *key;
    size_t cap;      /* 含结尾 NUL */
    char *val;
} kv_t;

/* 按需分配各键容量，避免为 768 字节的 video_history 让所有键都占用大缓冲。 */
static char s_val_brightness[16];
static char s_auto_light[4];
static char s_clock_idle[8];
static char s_pet_rec[8];
static char s_val_volume[16];
static char s_val_music_loop[16];
static char s_val_video_max_h[16];
static char s_val_video_fit[16];
static char s_val_video_loop[16];
static char s_val_last_music[320];
static char s_val_last_music_pos[16];
static char s_val_video_history[769];

static kv_t s_kv[KV_COUNT] = {
    {"brightness",     sizeof(s_val_brightness),     s_val_brightness},
    {"volume",         sizeof(s_val_volume),         s_val_volume},
    {"music_loop",     sizeof(s_val_music_loop),     s_val_music_loop},
    {"video_max_h",    sizeof(s_val_video_max_h),    s_val_video_max_h},
    {"video_fit",      sizeof(s_val_video_fit),      s_val_video_fit},
    {"video_loop",     sizeof(s_val_video_loop),     s_val_video_loop},
    {"last_music",     sizeof(s_val_last_music),     s_val_last_music},
    {"last_music_pos", sizeof(s_val_last_music_pos), s_val_last_music_pos},
    {"video_history",  sizeof(s_val_video_history),  s_val_video_history},
    {"auto_light",     sizeof(s_auto_light),         s_auto_light},
    {"clock_idle",     sizeof(s_clock_idle),         s_clock_idle},
    {"pet_rec_sec",    sizeof(s_pet_rec),            s_pet_rec},
};

static const char *const s_defaults[KV_COUNT] = {
    "80", "100", "0", "480", "0", "0", "", "0", "", "0", "60", "15",
};

_Static_assert(sizeof(s_defaults) / sizeof(s_defaults[0]) == KV_COUNT,
               "appcfg default/value table size mismatch");

/* Only the active filesystem transaction uses this workspace. */
static char s_io_line[CFG_LINE_BUF];
static char snapshot[1536];
static uint32_t revision, saved_revision;

static bool s_dirty;
static atomic_bool s_future_locked;
static int64_t s_first_dirty_ms;
static int64_t s_due_ms;
static int64_t s_retry_at_ms;
static int64_t s_backoff_ms;

typedef struct {
    bool saw_music_volume;
} parse_info_t;

typedef enum {
    CFG_PARSE_MISSING = 0,
    CFG_PARSE_OK,
    CFG_PARSE_LEGACY,
    CFG_PARSE_FUTURE,
    CFG_PARSE_INVALID,
} cfg_parse_result_t;

typedef enum {
    HDR_NONE = 0,
    HDR_OK,
    HDR_FUTURE,
    HDR_INVALID,
} hdr_result_t;

static int cfg_mkdir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

static bool cfg_flush_sync(FILE *f)
{
    if (fflush(f) != 0) {
        return false;
    }
#ifdef _WIN32
    return _commit(_fileno(f)) == 0;
#else
    return fsync(fileno(f)) == 0;
#endif
}

static bool remove_if_exists(const char *path)
{
    if (remove(path) == 0) {
        return true;
    }
    return errno == ENOENT;
}

static int64_t cfg_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static kv_t *kv_find(const char *key)
{
    for (size_t i = 0; i < KV_COUNT; i++) {
        if (strcmp(s_kv[i].key, key) == 0) {
            return &s_kv[i];
        }
    }
    return NULL;
}

static kv_t *kv_find_with_alias(const char *key, bool *is_alias)
{
    if (is_alias) {
        *is_alias = false;
    }
    kv_t *kv = kv_find(key);
    if (!kv && strcmp(key, "music_volume") == 0) {
        kv = kv_find("volume");   /* 旧配置迁移：音乐音量 → 全局音量 */
        if (kv && is_alias) {
            *is_alias = true;
        }
    }
    return kv;
}

static bool kv_value_fits(const kv_t *kv, const char *val)
{
    if (!kv || !val) {
        return false;
    }
    size_t n = strlen(val);
    if (n >= kv->cap) {
        return false;
    }
    return memchr(val, '\n', n) == NULL && memchr(val, '\r', n) == NULL;
}

static void kv_raw_copy(kv_t *kv, const char *val)
{
    size_t n = strlen(val);
    if (n >= kv->cap) {
        n = kv->cap - 1;
    }
    memcpy(kv->val, val, n);
    kv->val[n] = '\0';
}

/* 返回 -1 非法，0 未变化（去重），1 已更新（尚未标脏）。 */
static int kv_set_value(kv_t *kv, const char *val)
{
    if (!kv_value_fits(kv, val)) {
        return -1;
    }
    if (strcmp(kv->val, val) == 0) {
        return 0;
    }
    kv_raw_copy(kv, val);
    return 1;
}

static void trim_eol(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = '\0';
    }
}

static uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static hdr_result_t parse_header(const char *line, int *out_version)
{
    static const char magic[] = "#APP_CFG";
    if (strncmp(line, magic, sizeof(magic) - 1) != 0) {
        return HDR_NONE;
    }
    const size_t plen = strlen(CFG_HEADER_PREFIX);
    if (strncmp(line, CFG_HEADER_PREFIX, plen) != 0) {
        return HDR_INVALID;
    }
    const char *p = line + plen;
    if (*p < '0' || *p > '9') {
        return HDR_INVALID;
    }
    int version = 0;
    while (*p >= '0' && *p <= '9') {
        if (version > 100000) {
            return HDR_INVALID;
        }
        version = version * 10 + (*p - '0');
        p++;
    }
    if (*p != '\0') {
        return HDR_INVALID;
    }
    if (version > CFG_VERSION) {
        return HDR_FUTURE;
    }
    if (version != CFG_VERSION) {
        return HDR_INVALID;
    }
    if (out_version) {
        *out_version = version;
    }
    return HDR_OK;
}

static bool probe_future_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    bool future = false;
    if (fgets(s_io_line, sizeof(s_io_line), f)) {
        trim_eol(s_io_line);
        future = parse_header(s_io_line, NULL) == HDR_FUTURE;
    }
    fclose(f);
    return future;
}

static bool any_config_future(void)
{
    return probe_future_file(CFG_FILE) ||
           probe_future_file(CFG_TMP) ||
           probe_future_file(CFG_BAK);
}

static bool parse_footer_line(const char *line, uint32_t *out_crc)
{
    const size_t plen = strlen(CFG_FOOTER_PREFIX);
    if (strncmp(line, CFG_FOOTER_PREFIX, plen) != 0 || strlen(line) != plen + 8) {
        return false;
    }
    const char *p = line + plen;
    uint32_t crc = 0;
    for (int i = 0; i < 8; i++) {
        char c = p[i];
        int d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            return false;
        }
        crc = (crc << 4) | (uint32_t)d;
    }
    *out_crc = crc;
    return true;
}

static bool parse_payload_line(char *line, bool apply, parse_info_t *info)
{
    if (line[0] == '\0') {
        return true;
    }
    char *eq = strchr(line, '=');
    if (!eq) {
        return false;
    }
    *eq = '\0';
    const char *key = line;
    const char *val = eq + 1;
    bool is_alias = false;
    kv_t *kv = kv_find_with_alias(key, &is_alias);
    if (!kv) {
        return false;
    }
    if (!kv_value_fits(kv, val)) {
        return false;
    }
    if (is_alias && info) {
        info->saw_music_volume = true;
    }
    if (apply) {
        kv_raw_copy(kv, val);
    }
    return true;
}

static cfg_parse_result_t parse_config_file(const char *path, bool apply, parse_info_t *info)
{
    if (info) {
        memset(info, 0, sizeof(*info));
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return CFG_PARSE_MISSING;
    }

    if (!fgets(s_io_line, sizeof(s_io_line), f)) {
        fclose(f);
        return CFG_PARSE_INVALID;
    }
    size_t raw_len = strlen(s_io_line);
    bool first_has_nl = raw_len > 0 && s_io_line[raw_len - 1] == '\n';
    if (!first_has_nl && !feof(f)) {
        fclose(f);
        return CFG_PARSE_INVALID;   /* 行过长或读取异常 */
    }
    uint32_t first_crc = crc32_update(0, s_io_line, raw_len);
    trim_eol(s_io_line);

    hdr_result_t hdr = parse_header(s_io_line, NULL);
    if (hdr == HDR_FUTURE) {
        fclose(f);
        return CFG_PARSE_FUTURE;
    }
    if (hdr == HDR_INVALID) {
        fclose(f);
        return CFG_PARSE_INVALID;
    }

    bool ok = true;
    if (hdr == HDR_OK) {
        uint32_t crc = first_crc;
        uint32_t expected = 0;
        bool saw_footer = false;
        while (ok) {
            if (!fgets(s_io_line, sizeof(s_io_line), f)) {
                if (ferror(f)) {
                    ok = false;
                }
                break;
            }
            raw_len = strlen(s_io_line);
            bool has_nl = raw_len > 0 && s_io_line[raw_len - 1] == '\n';
            if (!has_nl && !feof(f)) {
                ok = false;
                break;
            }
            if (saw_footer) {
                ok = false;   /* 校验行之后不允许再有任何内容 */
                break;
            }
            if (strncmp(s_io_line, CFG_FOOTER_PREFIX, strlen(CFG_FOOTER_PREFIX)) == 0) {
                trim_eol(s_io_line);
                if (!parse_footer_line(s_io_line, &expected)) {
                    ok = false;
                    break;
                }
                saw_footer = true;
                continue;
            }
            crc = crc32_update(crc, s_io_line, raw_len);
            trim_eol(s_io_line);
            if (!parse_payload_line(s_io_line, apply, info)) {
                ok = false;
                break;
            }
        }
        fclose(f);
        if (!ok || !saw_footer || crc != expected) {
            return CFG_PARSE_INVALID;
        }
        return CFG_PARSE_OK;
    }

    /* 旧版无版本头格式：严格逐行 key=value，至少识别一个配置项。 */
    int recognized = 0;
    if (s_io_line[0] != '\0') {
        if (!parse_payload_line(s_io_line, apply, info)) {
            ok = false;
        } else {
            recognized++;
        }
    }
    while (ok && fgets(s_io_line, sizeof(s_io_line), f)) {
        raw_len = strlen(s_io_line);
        bool has_nl = raw_len > 0 && s_io_line[raw_len - 1] == '\n';
        if (!has_nl && !feof(f)) {
            ok = false;
            break;
        }
        trim_eol(s_io_line);
        if (s_io_line[0] == '\0') {
            continue;
        }
        if (!parse_payload_line(s_io_line, apply, info)) {
            ok = false;
            break;
        }
        recognized++;
    }
    if (ok && ferror(f)) {
        ok = false;
    }
    fclose(f);
    if (!ok || recognized == 0) {
        return CFG_PARSE_INVALID;
    }
    return CFG_PARSE_LEGACY;
}

static void mark_dirty(void)
{
    ++revision;
    if (s_future_locked) {
        return;
    }
    int64_t now = cfg_now_ms();
    if (!s_dirty) {
        s_dirty = true;
        s_first_dirty_ms = now;
        s_due_ms = now + CFG_WRITE_DELAY_MS;
        s_retry_at_ms = 0;
        s_backoff_ms = 0;
    } else {
        int64_t due = now + CFG_WRITE_DELAY_MS;
        int64_t cap = s_first_dirty_ms + CFG_WRITE_MAX_DELAY_MS;
        if (due > cap) {
            due = cap;
        }
        s_due_ms = due;
    }
}

static void note_save_failure(int64_t now)
{
    if (s_backoff_ms < CFG_RETRY_MIN_MS) {
        s_backoff_ms = CFG_RETRY_MIN_MS;
    } else if (s_backoff_ms > CFG_RETRY_MAX_MS / 2) {
        s_backoff_ms = CFG_RETRY_MAX_MS;
    } else {
        s_backoff_ms *= 2;
    }
    if (s_backoff_ms > CFG_RETRY_MAX_MS) {
        s_backoff_ms = CFG_RETRY_MAX_MS;
    }
    s_retry_at_ms = now + s_backoff_ms;
}

static bool copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) {
        return false;
    }
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    bool ok = true;
    while (ok) {
        size_t n = fread(s_io_line, 1, sizeof(s_io_line), in);
        if (n > 0 && fwrite(s_io_line, 1, n, out) != n) {
            ok = false;
            break;
        }
        if (n < sizeof(s_io_line)) {
            if (ferror(in)) {
                ok = false;
            }
            break;
        }
    }
    if (ok && !cfg_flush_sync(out)) {
        ok = false;
    }
    if (fclose(out) != 0) {
        ok = false;
    }
    fclose(in);
    if (!ok) {
        remove(dst);
    }
    return ok;
}

static bool take_snapshot(void)
{
    size_t used = 0;
    for (size_t i = 0; i < KV_COUNT; ++i) {
        size_t n = strlen(s_kv[i].val) + 1;
        if (n > sizeof(snapshot) - used) return false;
        memcpy(snapshot + used, s_kv[i].val, n);
        used += n;
    }
    saved_revision = revision;
    return true;
}

static bool write_temp_config(void)
{
    FILE *f = fopen(CFG_TMP, "wb");
    if (!f) {
        ESP_LOGW(TAG, "无法创建临时配置 %s", CFG_TMP);
        return false;
    }
    uint32_t crc = 0;
    bool ok = true;
    size_t header_len = strlen(CFG_HEADER_LINE);
    crc = crc32_update(crc, CFG_HEADER_LINE, header_len);
    if (fwrite(CFG_HEADER_LINE, 1, header_len, f) != header_len) {
        ok = false;
    }
    const char *value = snapshot;
    for (size_t i = 0; ok && i < KV_COUNT; i++) {
        int n = snprintf(s_io_line, sizeof(s_io_line), "%s=%s\n",
                         s_kv[i].key, value);
        value += strlen(value) + 1;
        if (n < 0 || (size_t)n >= sizeof(s_io_line)) {
            ok = false;
            break;
        }
        crc = crc32_update(crc, s_io_line, (size_t)n);
        if (fwrite(s_io_line, 1, (size_t)n, f) != (size_t)n) {
            ok = false;
            break;
        }
    }
    if (ok) {
        int n = snprintf(s_io_line, sizeof(s_io_line), CFG_FOOTER_PREFIX "%08lX\n",
                         (unsigned long)crc);
        if (n < 0 || (size_t)n >= sizeof(s_io_line) ||
            fwrite(s_io_line, 1, (size_t)n, f) != (size_t)n) {
            ok = false;
        }
    }
    if (ok && !cfg_flush_sync(f)) {
        ok = false;
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        ESP_LOGW(TAG, "写入临时配置失败");
        remove(CFG_TMP);
    }
    return ok;
}

static bool save_all(void)
{
    if (s_future_locked || any_config_future()) {
        s_future_locked = true;
        ESP_LOGW(TAG, "检测到更高版本配置文件，跳过保存以保护原文件");
        return false;
    }

    cfg_mkdir(CFG_DIR);
    if (!write_temp_config()) {
        return false;
    }

    /* 同目录临时文件先完整校验，再进入替换流程。 */
    if (parse_config_file(CFG_TMP, false, NULL) != CFG_PARSE_OK) {
        ESP_LOGW(TAG, "临时配置校验失败");
        remove(CFG_TMP);
        return false;
    }

    cfg_parse_result_t main_res = parse_config_file(CFG_FILE, false, NULL);
    if (main_res == CFG_PARSE_FUTURE) {
        s_future_locked = true;
        remove(CFG_TMP);
        return false;
    }

    if (main_res == CFG_PARSE_OK || main_res == CFG_PARSE_LEGACY) {
        if (!remove_if_exists(CFG_BAK)) {
            ESP_LOGW(TAG, "无法更新备份 %s", CFG_BAK);
            remove(CFG_TMP);
            return false;
        }
        if (rename(CFG_FILE, CFG_BAK) != 0) {
            ESP_LOGW(TAG, "无法备份当前配置");
            remove(CFG_TMP);
            return false;
        }
        if (rename(CFG_TMP, CFG_FILE) != 0) {
            ESP_LOGW(TAG, "无法替换主配置");
            if (rename(CFG_BAK, CFG_FILE) == 0) {
                remove(CFG_TMP);   /* 已恢复旧主文件，丢弃失败的新临时文件 */
            }
            return false;
        }
        return true;
    }

    if (main_res == CFG_PARSE_INVALID) {
        if (!remove_if_exists(CFG_FILE)) {
            ESP_LOGW(TAG, "无法移除损坏的主配置");
            remove(CFG_TMP);
            return false;
        }
    }

    if (rename(CFG_TMP, CFG_FILE) != 0) {
        ESP_LOGW(TAG, "无法启用新配置");
        return false;   /* 保留已校验临时文件，重启后可恢复 */
    }
    return true;
}

static void complete_save(bool ok)
{
    if (!ok) {
        note_save_failure(cfg_now_ms());
    } else if (saved_revision == revision) {
        s_dirty = false;
        s_backoff_ms = 0;
        s_retry_at_ms = 0;
        s_due_ms = 0;
        s_first_dirty_ms = 0;
    }
}

#ifdef ESP_PLATFORM
// The UI owns the live settings. A single writer owns snapshot and s_io_line
// from notification until publication of the result, including CRC and rename.
static TaskHandle_t writer;
enum { IDLE, WRITING, SAVED, FAILED };
static atomic_int job;

static void config_writer(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int64_t start = cfg_now_ms();
        bool ok = save_all();
        ESP_LOGI(TAG, "Background save %s in %lld ms", ok ? "OK" : "failed",
                 (long long)(cfg_now_ms() - start));
        atomic_store(&job, ok ? SAVED : FAILED);
    }
}
#endif

static void maybe_save(bool force)
{
#ifdef ESP_PLATFORM
    int result;
    while ((result = atomic_load(&job)) == WRITING) {
        if (!force) return;
        vTaskDelay(1);
    }
    if (result != IDLE) {
        complete_save(result == SAVED);
        atomic_store(&job, IDLE);
    }
#endif
    if (!s_dirty || s_future_locked) return;
    int64_t now = cfg_now_ms();
    if (!force && (now < s_due_ms || now < s_retry_at_ms)) return;
    if (!take_snapshot()) {
        note_save_failure(now);
        return;
    }
#ifdef ESP_PLATFORM
    if (!force && writer) {
        atomic_store(&job, WRITING);
        xTaskNotifyGive(writer);
        return;
    }
#endif
    complete_save(save_all());
}

static bool promote_tmp_to_main(void)
{
    if (probe_future_file(CFG_FILE) || probe_future_file(CFG_TMP)) {
        return false;
    }
    if (!remove_if_exists(CFG_FILE)) {
        return false;
    }
    return rename(CFG_TMP, CFG_FILE) == 0;
}

static bool restore_backup_to_main(void)
{
    if (probe_future_file(CFG_FILE) ||
        probe_future_file(CFG_TMP) ||
        probe_future_file(CFG_BAK)) {
        return false;
    }
    cfg_parse_result_t r = parse_config_file(CFG_BAK, false, NULL);
    if (r != CFG_PARSE_OK && r != CFG_PARSE_LEGACY) {
        return false;
    }
    if (!copy_file(CFG_BAK, CFG_TMP)) {
        return false;
    }
    r = parse_config_file(CFG_TMP, false, NULL);
    if (r != CFG_PARSE_OK && r != CFG_PARSE_LEGACY) {
        remove(CFG_TMP);
        return false;
    }
    if (!remove_if_exists(CFG_FILE)) {
        remove(CFG_TMP);
        return false;
    }
    if (rename(CFG_TMP, CFG_FILE) != 0) {
        return false;   /* 保留已校验临时文件，备份也仍在 */
    }
    return true;
}

static bool migrate_old_video_cfg(void)
{
    FILE *f = fopen(OLD_VIDEO_CFG, "rb");
    if (!f) {
        return false;
    }
    char line[64];
    int v = 0;
    bool migrated = false;
    if (fgets(line, sizeof(line), f) &&
        sscanf(line, "max_h=%d", &v) == 1 &&
        (v == 240 || v == 360 || v == 480 || v == 720)) {
        kv_t *kv = kv_find("video_max_h");
        if (kv) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", v);
            kv_raw_copy(kv, buf);
            migrated = true;
        }
    }
    fclose(f);
    return migrated;
}

static void reset_runtime_state(void)
{
    for (size_t i = 0; i < KV_COUNT; i++) {
        kv_raw_copy(&s_kv[i], s_defaults[i]);
    }
    s_dirty = false;
    s_future_locked = false;
    s_first_dirty_ms = 0;
    s_due_ms = 0;
    s_retry_at_ms = 0;
    s_backoff_ms = 0;
}

void appcfg_init(void)
{
#ifdef ESP_PLATFORM
    if (writer) maybe_save(true);
    else if (xTaskCreate(config_writer, "cfg_save", 5120, NULL, 2, &writer) != pdPASS)
        ESP_LOGW(TAG, "No config worker, using synchronous saves");
#endif
    reset_runtime_state();
    cfg_mkdir(CFG_DIR);

    bool main_future = probe_future_file(CFG_FILE);
    bool tmp_future = probe_future_file(CFG_TMP);
    bool bak_future = probe_future_file(CFG_BAK);
    if (main_future || tmp_future || bak_future) {
        s_future_locked = true;
        ESP_LOGW(TAG, "检测到更高版本配置文件，已进入只读保护，不覆盖原文件");
    }
    if (main_future) {
        appcfg_log_all();
        return;
    }

    bool loaded = false;
    bool need_rewrite = false;
    parse_info_t info = {0};

    cfg_parse_result_t main_res = parse_config_file(CFG_FILE, false, NULL);
    if (main_res == CFG_PARSE_FUTURE) {
        s_future_locked = true;
        appcfg_log_all();
        return;
    }
    if (main_res == CFG_PARSE_OK || main_res == CFG_PARSE_LEGACY) {
        cfg_parse_result_t applied = parse_config_file(CFG_FILE, true, &info);
        if (applied == CFG_PARSE_OK || applied == CFG_PARSE_LEGACY) {
            loaded = true;
            need_rewrite = (main_res == CFG_PARSE_LEGACY) || info.saw_music_volume;
        }
    }

    if (!loaded) {
        if (!tmp_future) {
            cfg_parse_result_t tmp_res = parse_config_file(CFG_TMP, false, NULL);
            if (tmp_res == CFG_PARSE_OK &&
                promote_tmp_to_main()) {
                cfg_parse_result_t applied = parse_config_file(CFG_FILE, true, &info);
                if (applied == CFG_PARSE_OK || applied == CFG_PARSE_LEGACY) {
                    loaded = true;
                    need_rewrite = (tmp_res == CFG_PARSE_LEGACY) || info.saw_music_volume;
                    ESP_LOGI(TAG, "已从临时文件恢复配置");
                }
            }
        }
        if (!loaded && !bak_future) {
            cfg_parse_result_t bak_res = parse_config_file(CFG_BAK, false, NULL);
            if ((bak_res == CFG_PARSE_OK || bak_res == CFG_PARSE_LEGACY) &&
                restore_backup_to_main()) {
                cfg_parse_result_t applied = parse_config_file(CFG_FILE, true, &info);
                if (applied == CFG_PARSE_OK || applied == CFG_PARSE_LEGACY) {
                    loaded = true;
                    need_rewrite = (bak_res == CFG_PARSE_LEGACY) || info.saw_music_volume;
                    ESP_LOGI(TAG, "已从备份文件恢复配置");
                }
            }
        }
        if (!loaded) {
            if (!s_future_locked) {
                migrate_old_video_cfg();
            }
            need_rewrite = true;
            ESP_LOGW(TAG, "配置文件缺失或损坏，使用默认配置");
        }
    }

    if (!s_future_locked && (!loaded || need_rewrite)) {
        mark_dirty();
        maybe_save(true);
    }
    appcfg_log_all();
}

int appcfg_get_int(const char *key, int def)
{
    kv_t *kv = kv_find(key);
    if (!kv || kv->val[0] == '\0') {
        return def;
    }
    char *end;
    errno = 0;
    long n = strtol(kv->val, &end, 10);
    if (errno || *end || n < 0 || n > INT_MAX) return def;
    if (!strcmp(key, "pet_rec_sec")) {
        if (n!=5 && n!=10 && n!=15 && n!=30 && n!=60) return def;
    } else if (!strcmp(key, "clock_idle")) {
        if (n != 0 && n != 30 && n != 60 && n != 120 && n != 300) return def;
    } else if (!strcmp(key, "video_max_h")) {
        if (n != 240 && n != 360 && n != 480 && n != 720) return def;
    } else if (!strcmp(key, "brightness") || !strcmp(key, "volume")) {
        if (n > 100) return def;
    } else if (!strcmp(key, "music_loop")) {
        if (n > 2) return def;
    } else if ((!strcmp(key, "video_loop") || !strcmp(key, "video_fit") ||
                !strcmp(key, "auto_light")) && n > 1) return def;
    return (int)n;
}

const char *appcfg_get_str(const char *key, const char *def)
{
    kv_t *kv = kv_find(key);
    if (!kv || kv->val[0] == '\0') {
        return def ? def : "";
    }
    return kv->val;
}

void appcfg_set_int(const char *key, int value)
{
    kv_t *kv = kv_find(key);
    if (!kv) {
        ESP_LOGW(TAG, "未知配置项: %s", key ? key : "(null)");
        return;
    }
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d", value);
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return;
    }
    int changed = kv_set_value(kv, buf);
    if (changed < 0) {
        ESP_LOGW(TAG, "配置项 %s 值非法，已忽略", key);
        return;
    }
    if (changed == 0) {
        return;   /* 去重：值相同不标脏 */
    }
    mark_dirty();
    ESP_LOGI(TAG, "更新配置: %s=%d (待保存)", key, value);
}

void appcfg_set_str(const char *key, const char *value)
{
    kv_t *kv = kv_find(key);
    if (!kv) {
        ESP_LOGW(TAG, "未知配置项: %s", key ? key : "(null)");
        return;
    }
    const char *v = value ? value : "";
    int changed = kv_set_value(kv, v);
    if (changed < 0) {
        ESP_LOGW(TAG, "配置项 %s 值过长或包含换行，已忽略", key);
        return;
    }
    if (changed == 0) {
        return;   /* 去重：值相同不标脏 */
    }
    mark_dirty();
    ESP_LOGI(TAG, "更新配置: %s (长度 %u，待保存)", key, (unsigned)strlen(v));
}

void appcfg_set_last_music(const char *path, int pos_ms)
{
    kv_t *kp = kv_find("last_music");
    kv_t *ki = kv_find("last_music_pos");
    if (!kp || !ki) {
        return;
    }
    const char *p = path ? path : "";
    int pos = pos_ms > 0 ? pos_ms : 0;
    char pos_buf[16];
    int n = snprintf(pos_buf, sizeof(pos_buf), "%d", pos);
    if (n <= 0 || (size_t)n >= sizeof(pos_buf)) {
        return;
    }
    if (!kv_value_fits(kp, p) || !kv_value_fits(ki, pos_buf)) {
        ESP_LOGW(TAG, "播放记录过长或包含换行，已忽略");
        return;
    }
    if (strcmp(kp->val, p) == 0 && strcmp(ki->val, pos_buf) == 0) {
        return;   /* 去重 */
    }
    kv_raw_copy(kp, p);
    kv_raw_copy(ki, pos_buf);
    mark_dirty();
    ESP_LOGI(TAG, "更新播放记录: %s @ %d ms (待保存)", p, pos);
}

void appcfg_flush(void)
{
    maybe_save(true);
}

void appcfg_poll(void)
{
    maybe_save(false);
}

void appcfg_reset_defaults(void)
{
    bool changed = false;
    for (size_t i = 0; i < KV_COUNT; i++) {
        if (strcmp(s_kv[i].val, s_defaults[i]) != 0) {
            kv_raw_copy(&s_kv[i], s_defaults[i]);
            changed = true;
        }
    }
    if (changed) {
        mark_dirty();
        ESP_LOGI(TAG, "配置已恢复默认值 (待保存)");
    }
}

void appcfg_log_all(void)
{
    ESP_LOGI(TAG, "当前配置: brightness=%s volume=%s music_loop=%s "
                  "video_max_h=%s video_fit=%s video_loop=%s last_music=%s@%sms "
                  "video_history_bytes=%u",
             appcfg_get_str("brightness", "80"),
             appcfg_get_str("volume", "100"),
             appcfg_get_str("music_loop", "0"),
             appcfg_get_str("video_max_h", "480"),
             appcfg_get_str("video_fit", "0"),
             appcfg_get_str("video_loop", "0"),
             appcfg_get_str("last_music", ""),
             appcfg_get_str("last_music_pos", "0"),
             (unsigned)strlen(appcfg_get_str("video_history", "")));
}
