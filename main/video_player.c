#include "avi_prefetch.h"
#include "filemgr.h"
/*
 * 视频播放器：MJPEG AVI + PCM/MP3 音频
 *
 * 视频帧用 S31 硬件 JPEG 解码（按 8 的倍数/MCU 对齐），再最近邻缩放到显示区。
 * 音频推入 music_player 的 A2DP 共享环形缓冲，由蓝牙输出。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <stdatomic.h>
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "driver/jpeg_decode.h"
#include "driver/ppa.h"
#include "driver/temperature_sensor.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_extractor.h"
#include "esp_extractor_defaults.h"
#include "esp_h264_dec.h"
#include "esp_h264_dec_sw.h"
#include "h264bsd_decoder.h"
#include "settings.h"
#include "esp_audio_dec.h"
#include "esp_aac_dec.h"
#include "lvgl.h"

#include "video_player.h"
#include "music_player.h"
#include "music_bt.h"

static const char *TAG = "video";

#define MOUNT_POINT "/sdcard"

/* 启用一次性的 PPA 色彩转换自测（验证正确性与耗时） */
#define VIDEO_PPA_SELFTEST 0
#define VIDEO_PPA_ALIGN 128u
#define VIDEO_FB_ALLOC_BYTES_FOR(w, h) ((((w) * (h) * 2u) + (VIDEO_PPA_ALIGN - 1u)) & ~(VIDEO_PPA_ALIGN - 1u))

/* 显示区由主题布局决定；默认 460×340。 */
static uint32_t s_view_w = VIDEO_AREA_W;
static uint32_t s_view_h = VIDEO_AREA_H;
static uint32_t s_fb_alloc_bytes = VIDEO_FB_ALLOC_BYTES_FOR(VIDEO_AREA_W, VIDEO_AREA_H);

#if VIDEO_PPA_SELFTEST
static void ppa_selftest(void);
#endif

/* ---------------- 工具 ---------------- */
static void *ps_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!p) {
        p = malloc(n);
    }
    return p;
}

static temperature_sensor_handle_t s_tsens = NULL;
static bool s_tsens_tried = false;

/* S31 内部温度，范围 20~100℃；不可用时返回 -100 */
static float chip_temp_c(void)
{
    if (!s_tsens_tried) {
        s_tsens_tried = true;
        temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
        esp_err_t e = temperature_sensor_install(&cfg, &s_tsens);
        if (e == ESP_OK) {
            e = temperature_sensor_enable(s_tsens);
            if (e != ESP_OK) {
                temperature_sensor_uninstall(s_tsens);
                s_tsens = NULL;
            }
        }
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "温度传感器不可用: %s", esp_err_to_name(e));
        }
    }
    return video_chip_temperature();
}

float video_chip_temperature(void)
{
    if (!s_tsens) {
        return -100.0f;
    }
    float t = -100.0f;
    if (temperature_sensor_get_celsius(s_tsens, &t) != ESP_OK) {
        return -100.0f;
    }
    return t;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* ---------------- 帧缓冲（3 缓冲轮换） ---------------- */
static uint8_t *s_fb[3] = {NULL, NULL, NULL};
static uint32_t s_fb_cap[3];
static uint32_t s_fb_w[3], s_fb_h[3];
static volatile int s_show_idx = -1;
static volatile int s_ready_idx = -1;
static volatile uint32_t s_seq = 0;
static SemaphoreHandle_t s_fb_mtx = NULL;

/* ---------------- 播放任务 ---------------- */
static char s_play_path[VIDEO_PATH_MAX];
static uint32_t s_max_height = 360;
static volatile bool s_stretch = false;
static volatile bool s_stop = false;
static volatile bool s_paused = false;
static volatile bool s_finished = false;
static atomic_bool s_running;
static volatile uint32_t s_pos_ms = 0;
static volatile uint32_t s_dur_ms = 0;
static volatile uint32_t s_seek_ms = 0;
static bool s_cur_mp4 = false;
static atomic_bool s_mp4_behind;

bool video_player_is_mjpeg(void) { return s_running && !s_cur_mp4 && !s_stop; }

bool video_player_mp4_behind(void)
{
    return s_cur_mp4 && s_running && !s_stop && !s_finished && atomic_load(&s_mp4_behind);
}

static char s_err[256] = "";


/* ---------------- 视频文件扫描 ---------------- */
static video_file_t *s_files = NULL;
static int s_file_count = 0;

static bool is_video(const char *name)
{
    size_t l = strlen(name);
    if (l > 4 && strcasecmp(name + l - 4, ".avi") == 0) {
        return true;
    }
    if (l > 4 && (strcasecmp(name + l - 4, ".mp4") == 0 || strcasecmp(name + l - 4, ".m4v") == 0)) {
        return true;
    }
    return false;
}

// Only the converter's trailing _partNNN.avi convention participates.
static bool avi_part_path(const char *first, unsigned number, char path[VIDEO_PATH_MAX])
{
    size_t len = strlen(first);
    if (len <= 12 || len >= VIDEO_PATH_MAX || number < 1 || number > 999 ||
        strcasecmp(first + len - 12, "_part001.avi")) return false;
    memcpy(path, first, len + 1);
    path[len-7] = '0' + number/100;
    path[len-6] = '0' + number/10%10;
    path[len-5] = '0' + number%10;
    return true;
}

static int group_video_parts(video_file_t *files, int count)
{
    char path[VIDEO_PATH_MAX];
    for (int i = 0; i < count; ++i) files[i].parts = 1;
    for (int i = 0; i < count; ++i) {
        for (int n = 2; n <= count && avi_part_path(files[i].path, n, path); ++n) {
            int j = 0;
            while (j < count && strcasecmp(files[j].path, path)) ++j;
            if (j == count) break;
            files[j].parts = 0;
            files[i].parts++;
        }
    }
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        if (!files[i].parts) continue;
        if (kept != i) files[kept] = files[i];
        kept++;
    }
    return kept;
}

void video_file_title(const video_file_t *file, char title[VIDEO_PATH_MAX])
{
    const char *name = strrchr(file->path, '/');
    name = name ? name + 1 : file->path;
    size_t len = strlen(name);
    if (file->parts > 1 && len > 12)
        snprintf(title, VIDEO_PATH_MAX, "%.*s.avi (%u)", (int)len-12, name, (unsigned)file->parts);
    else
        snprintf(title, VIDEO_PATH_MAX, "%s", name);
}

static void scan_dir(const char *dir, int depth)
{
    if (s_file_count >= VIDEO_MAX_FILES) {
        return;
    }
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && s_file_count < VIDEO_MAX_FILES) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (depth == 0 && strcmp(ent->d_name, "config") == 0) {
            continue;
        }
        char path[VIDEO_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (n < 0 || n >= (int)sizeof(path)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth < 2) {
                scan_dir(path, depth + 1);
            }
            continue;
        }
        if (is_video(ent->d_name)) {
            snprintf(s_files[s_file_count].path, VIDEO_PATH_MAX, "%s", path);
            s_files[s_file_count].size = (st.st_size > 0) ? (uint32_t)st.st_size : 0;
            s_file_count++;
        }
    }
    closedir(d);
}

int video_player_scan(void)
{
    s_file_count = 0;
    scan_dir(MOUNT_POINT, 0);
    s_file_count = group_video_parts(s_files, s_file_count);
    ESP_LOGI(TAG, "扫描完成: %d 个视频", s_file_count);
    return s_file_count;
}

static bool video_ensure_frame_buffers(void)
{
    if (!s_fb_mtx) {
        return false;
    }
    xSemaphoreTake(s_fb_mtx, portMAX_DELAY);
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        /* 主题尺寸变化后，旧缓冲容量不足则释放重建；容量够则复用。 */
        if (s_fb[i] && s_fb_cap[i] < s_fb_alloc_bytes) {
            heap_caps_free(s_fb[i]);
            s_fb[i] = NULL;
            s_fb_cap[i] = 0;
        }
        if (!s_fb[i]) {
            /* PPA 输出要求缓存行对齐；多分配一点使 buffer_size 也能按 128 对齐 */
            s_fb[i] = heap_caps_aligned_alloc(VIDEO_PPA_ALIGN, s_fb_alloc_bytes,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
            if (s_fb[i]) {
                s_fb_cap[i] = s_fb_alloc_bytes;
            } else {
                ok = false;
            }
        }
    }
    xSemaphoreGive(s_fb_mtx);
    return ok;
}

void video_player_init(void)
{
    if (!s_files) {
        s_files = ps_malloc(sizeof(video_file_t) * VIDEO_MAX_FILES);
    }
    s_fb_mtx = xSemaphoreCreateMutex();
    /* 帧缓冲按需分配：第一次播放视频时才申请，离开视频页后释放 */
    esp_extractor_register_default();
    video_player_scan();
    ESP_LOGI(TAG, "芯片温度(初始化): %.1f", chip_temp_c());
#if VIDEO_PPA_SELFTEST
    ppa_selftest();
#endif
}

const video_file_t *video_player_files(int *count)
{
    if (count) {
        *count = s_file_count;
    }
    return s_files;
}

/* ---------------- AVI 解析 ---------------- */
typedef struct {
    uint32_t width, height;
    uint32_t frame_us;
    uint32_t total_frames;
    uint32_t video_scale, video_rate;
    uint32_t movi_start, movi_end, super_pos, super_size, riff_end;
    int video_stream;
    int audio_stream;
    uint32_t video_handler;
    bool has_audio;
    uint16_t audio_format;
    uint16_t audio_channels;
    uint16_t audio_bits;
    uint32_t audio_rate;
    uint32_t idx1_data, idx1_size;   /* 传统 AVI 帧索引（<1GB 拖动用） */
} avi_t;

// FAT32 supports offsets above LONG_MAX. Use FatFs directly throughout AVI
// playback so buffered stdio never interprets the high bit as a negative seek.
static FIL *avi_open(const char *path)
{
    int drive = filemgr_sd_drive();
    if (drive < 0 || drive >= FF_VOLUMES || strncmp(path, MOUNT_POINT "/", sizeof(MOUNT_POINT))) return NULL;
    char name[VIDEO_PATH_MAX + 3];
    snprintf(name, sizeof(name), "%d:%s", drive, path + sizeof(MOUNT_POINT) - 1);
    FIL *fp = calloc(1, sizeof(*fp));
    if (fp && f_open(fp, name, FA_READ) != FR_OK) { free(fp); return NULL; }
    return fp;
}

static int avi_seek_abs(FIL *fp, uint64_t offset)
{
    return offset > f_size(fp) || f_lseek(fp, (FSIZE_t)offset) != FR_OK || f_tell(fp) != offset;
}

static size_t avi_read(FIL *fp, void *dst, size_t size)
{
    UINT n = 0;
    return f_read(fp, dst, size, &n) == FR_OK ? n : 0;
}

static void parse_strl(FIL *fp, uint32_t start, uint32_t end, avi_t *avi, int stream_idx)
{
    uint32_t pos = start;
    char fcc[5] = {0};
    uint32_t scale = 0, rate = 0, length = 0;
    while ((uint64_t)pos + 8 <= end) {
        if (avi_seek_abs(fp, pos) != 0) {
            break;
        }
        uint8_t hdr[8];
        if (avi_read(fp, hdr, 8) != 8) {
            break;
        }
        uint32_t sz = le32(hdr + 4);
        if ((uint64_t)pos + 8 + sz + (sz & 1) > end) break;
        if (!memcmp(hdr, "strh", 4)) {
            uint8_t b[64];
            memset(b, 0, sizeof(b));
            size_t n = avi_read(fp, b, (sz < sizeof(b)) ? sz : sizeof(b));
            if (n >= 36) {
                memcpy(fcc, b, 4);
                fcc[4] = 0;
                scale = le32(b + 20);
                rate = le32(b + 24);
                length = le32(b + 32);
                if (!memcmp(fcc, "vids", 4)) {
                    avi->video_handler = le32(b + 4);
                    avi->video_stream = stream_idx;
                    avi->video_scale = scale;
                    avi->video_rate = rate;
                    if (avi->frame_us == 0 && scale && rate) {
                        avi->frame_us = (uint32_t)((uint64_t)scale * 1000000 / rate);
                    }
                    if (length != UINT32_MAX && length > avi->total_frames) {
                        avi->total_frames = length;
                    }
                }
            }
        } else if (!memcmp(hdr, "indx", 4) && !memcmp(fcc, "vids", 4) && sz >= 24) {
            avi->super_pos = pos + 8;
            avi->super_size = sz;
        } else if (!memcmp(hdr, "strf", 4)) {
            uint8_t b[64];
            memset(b, 0, sizeof(b));
            size_t n = avi_read(fp, b, (sz < sizeof(b)) ? sz : sizeof(b));
            if (!memcmp(fcc, "vids", 4)) {
                if (n >= 20) {
                    avi->width = le32(b + 4);
                    int32_t hh = (int32_t)le32(b + 8);
                    avi->height = (hh < 0) ? (uint32_t)(-hh) : (uint32_t)hh;
                    avi->video_handler = le32(b + 16);
                }
            } else if (!memcmp(fcc, "auds", 4)) {
                if (n >= 16) {
                    avi->audio_format = le16(b + 0);
                    avi->audio_channels = le16(b + 2);
                    avi->audio_rate = le32(b + 4);
                    avi->audio_bits = le16(b + 14);
                    avi->has_audio = true;
                    avi->audio_stream = stream_idx;
                }
            }
        }
        pos += 8 + sz + (sz & 1);
    }
}

static void parse_hdrl(FIL *fp, uint32_t start, uint32_t end, avi_t *avi)
{
    uint32_t pos = start;
    int stream_idx = 0;
    while ((uint64_t)pos + 8 <= end) {
        if (avi_seek_abs(fp, pos) != 0) {
            break;
        }
        uint8_t hdr[8];
        if (avi_read(fp, hdr, 8) != 8) {
            break;
        }
        uint32_t sz = le32(hdr + 4);
        if ((uint64_t)pos + 8 + sz + (sz & 1) > end) break;
        if (!memcmp(hdr, "LIST", 4)) {
            char type[4];
            if (avi_read(fp, type, 4) != 4) {
                break;
            }
            if (!memcmp(type, "strl", 4)) {
                parse_strl(fp, pos + 12, pos + 8 + sz, avi, stream_idx);
                stream_idx++;
            } else if (!memcmp(type, "odml", 4) && sz >= 16) {
                uint8_t d[12];
                if (avi_read(fp, d, sizeof(d)) == sizeof(d) && !memcmp(d, "dmlh", 4) &&
                    le32(d+4) >= 4 && le32(d+4) <= sz-12) {
                    uint32_t frames = le32(d+8);
                    if (frames && frames != UINT32_MAX) avi->total_frames = frames;
                }
            }
        } else if (!memcmp(hdr, "avih", 4)) {
            uint8_t b[64];
            memset(b, 0, sizeof(b));
            size_t n = avi_read(fp, b, (sz < sizeof(b)) ? sz : sizeof(b));
            if (n >= 20) {
                avi->frame_us = le32(b + 0);
                uint32_t frames = le32(b + 16);
                if (frames != UINT32_MAX && frames > avi->total_frames) avi->total_frames = frames;
            }
        }
        pos += 8 + sz + (sz & 1);
    }
}

static bool avi_parse(FIL *fp, avi_t *avi, bool header_only)
{
    memset(avi, 0, sizeof(*avi));
    avi->video_stream = -1;
    avi->audio_stream = -1;
    if (avi_seek_abs(fp, 0) != 0) {
        return false;
    }
    uint8_t hdr[12];
    if (avi_read(fp, hdr, 12) != 12) {
        return false;
    }
    if (memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "AVI ", 4)) {
        return false;
    }
    if (8ULL + le32(hdr + 4) > f_size(fp)) return false;
    uint32_t riff_end = 8 + le32(hdr + 4);
    avi->riff_end = riff_end;
    uint32_t pos = 12;
    while ((uint64_t)pos + 8 <= riff_end) {
        if (avi_seek_abs(fp, pos) != 0) {
            break;
        }
        uint8_t ch[8];
        if (avi_read(fp, ch, 8) != 8) {
            break;
        }
        uint32_t sz = le32(ch + 4);
        if ((uint64_t)pos + 8 + sz + (sz & 1) > riff_end) break;
        if (!memcmp(ch, "LIST", 4)) {
            char type[4];
            if (avi_read(fp, type, 4) != 4) {
                break;
            }
            if (!memcmp(type, "hdrl", 4)) {
                parse_hdrl(fp, pos + 12, pos + 8 + sz, avi);
            } else if (!memcmp(type, "movi", 4)) {
                if (avi->movi_start == 0) {
                    avi->movi_start = pos + 12;
                    avi->movi_end = pos + 8 + sz;
                    if (header_only) break;
                }
            }
        } else if (!memcmp(ch, "idx1", 4)) {
            avi->idx1_data = pos + 8;
            avi->idx1_size = sz;
        }
        pos += 8 + sz + (sz & 1);
    }
    // A multi-RIFF avih can describe only the first RIFF. Sum durations
    // of the video superindex entries when the whole index is present.
    uint8_t index[24];
    if (avi->super_pos && !avi_seek_abs(fp, avi->super_pos) &&
        avi_read(fp, index, 24) == 24 && le16(index) == 4 && !index[3] &&
        index[8] == '0' + avi->video_stream / 10 && index[9] == '0' + avi->video_stream % 10 &&
        index[10] == 'd') {
        uint32_t count = le32(index + 4);
        if (count && count <= 4096 && count <= (avi->super_size - 24) / 16) {
            uint64_t frames = 0;
            for (uint32_t i=0; i<count; ++i) {
                if (avi_read(fp, index, 16) != 16 || !le32(index+12) || le32(index+4) ||
                    (uint64_t)le32(index) + le32(index+8) > f_size(fp)) { frames = 0; break; }
                frames += le32(index+12);
            }
            if (frames > avi->total_frames && frames < UINT32_MAX) avi->total_frames = frames;
        }
    }
    return avi->width > 0 && avi->height > 0 && avi->movi_start > 0;
}




static bool avi_read_at(FIL *fp, uint64_t pos, void *dst, size_t n)
{
    return pos <= f_size(fp) && n <= f_size(fp) - pos &&
           avi_seek_abs(fp, pos) == 0 && avi_read(fp, dst, n) == n;
}

static bool avi_odml_seek(FIL *fp, avi_t *avi, uint32_t frame, uint32_t *out)
{
    uint8_t h[32], e[16], tag[4];
    if (!avi->super_pos || !avi_read_at(fp, avi->super_pos, h, 24) ||
        le16(h) != 4 || h[3] != 0) return false;
    uint32_t n = le32(h + 4);
    if (n > (avi->super_size - 24) / 16 || n > 4096) return false;
    memcpy(tag, h + 8, 4);
    if (tag[0] != '0' + avi->video_stream / 10 || tag[1] != '0' + avi->video_stream % 10 ||
        tag[2] != 'd') return false;
    for (uint32_t i = 0; i < n && !s_stop; i++) {
        if (!avi_read_at(fp, (uint64_t)avi->super_pos + 24 + i * 16, e, 16)) return false;
        uint32_t duration = le32(e + 12);
        if (duration && frame >= duration) { frame -= duration; continue; }
        uint64_t ix = le32(e);
        if (le32(e + 4) || !avi_read_at(fp, ix, h, 32) || memcmp(h, "ix", 2) ||
            le16(h + 8) != 2 || h[10] || h[11] != 1 || memcmp(h + 16, tag, 4) ||
            le32(h + 24) || frame >= le32(h + 12) || 32ULL + frame * 8ULL > le32(h + 4))
            return false;
        if (!avi_read_at(fp, ix + 32 + frame * 8ULL, e, 8)) return false;
        uint64_t payload = (uint64_t)le32(h + 20) + le32(e);
        if (payload < 8 || !avi_read_at(fp, payload - 8, h, 8) || memcmp(h, tag, 4) ||
            le32(h + 4) != (le32(e + 4) & 0x7fffffff)) return false;
        uint64_t end = payload + le32(h + 4);
        uint64_t start = avi->movi_start, limit = avi->movi_end, next = avi->riff_end;
        // Locate the containing AVIX segment without reading preceding media.
        for (unsigned j = 0; end > limit && j < 64 && !s_stop; j++) {
            next += next & 1;
            if (!avi_read_at(fp, next, h, 12) || memcmp(h, "RIFF", 4) || memcmp(h+8,"AVIX",4)) return false;
            uint64_t pos = next + 12;
            next += 8ULL + le32(h+4);
            bool found = false;
            while (pos + 12 <= next && !s_stop) {
                if (!avi_read_at(fp, pos, h, 12)) return false;
                uint32_t len = le32(h+4);
                if (pos + 8 + len > next) return false;
                if (!memcmp(h,"LIST",4) && !memcmp(h+8,"movi",4)) {
                    start = pos + 12; limit = pos + 8 + len; found = true; break;
                }
                pos += 8ULL + len + (len & 1);
            }
            if (!found) return false;
        }
        if (payload - 8 < start || end > limit || limit > UINT32_MAX) return false;
        avi->movi_start = start;
        avi->movi_end = limit;
        *out = payload - 8;
        return true;
    }
    return false;
}

static bool avi_idx1_seek(FIL *fp, const avi_t *avi, uint32_t frame, uint32_t *out_pos, uint8_t *buf)
{
    if (!avi->idx1_data || avi->idx1_size < 16) {
        return false;
    }
    uint32_t entries = avi->idx1_size / 16;
    uint32_t base = avi->movi_start - 4;   /* 'movi' fourcc 位置 */
    if (!buf || (uint64_t)avi->idx1_data + avi->idx1_size > f_size(fp)) return false;
    uint32_t left = entries;
    uint32_t count = 0;
    if (avi_seek_abs(fp, avi->idx1_data) != 0) {
        return false;
    }
    while (left > 0 && !s_stop) {
        uint32_t batch = (left > 4096) ? 4096 : left;
        if (avi_read(fp, buf, batch * 16) != batch * 16) {
            break;
        }
        for (uint32_t i = 0; i < batch; i++) {
            const uint8_t *e = buf + i * 16;
            int sid = -1;
            if (e[0] >= '0' && e[0] <= '9' && e[1] >= '0' && e[1] <= '9') {
                sid = (e[0] - '0') * 10 + (e[1] - '0');
            }
            if (sid != avi->video_stream || e[2] != 'd') {
                continue;
            }
            if (count == frame) {
                uint32_t off = le32(e + 8);
                // Check both movi-relative and absolute idx1 offsets against the actual chunk.
                uint64_t candidates[] = {(uint64_t)base + off, off, (uint64_t)avi->movi_start + off};
                for (unsigned k = 0; k < 3; ++k) {
                    uint64_t pos = candidates[k];
                    uint8_t header[8];
                    if (pos < avi->movi_start || pos + 8 > avi->movi_end) continue;
                    if (avi_seek_abs(fp, pos) || avi_read(fp, header, 8) != 8) continue;
                    if (memcmp(header, e, 4) || pos + 8 + le32(header + 4) > avi->movi_end) continue;
                    *out_pos = (uint32_t)pos;
                    return true;
                }
                return false;
            }
            count++;
        }
        left -= batch;
    }
    return false;
}

/* ---------------- JPEG 解码（可复用引擎/缓冲） ---------------- */
typedef struct {
    int marker;
    int width;
    int height;
    int nf;
    int h0, v0;
} sof_info_t;

static bool parse_sof(const uint8_t *d, size_t n, sof_info_t *out)
{
    memset(out, 0, sizeof(*out));
    size_t i = 2;
    while (i + 4 < n) {
        if (d[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xD8 || m == 0xD9) {
            i += 2;
            continue;
        }
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0x00) {
            i += 2;
            continue;
        }
        uint16_t len = (uint16_t)((d[i + 2] << 8) | d[i + 3]);
        if (m >= 0xC0 && m <= 0xC3) {
            if (i + 12 > n) {
                return false;
            }
            out->marker = m;
            out->height = (d[i + 5] << 8) | d[i + 6];
            out->width = (d[i + 7] << 8) | d[i + 8];
            out->nf = d[i + 9];
            if (out->nf >= 1) {
                out->h0 = (d[i + 11] >> 4) & 0x0F;
                out->v0 = d[i + 11] & 0x0F;
            }
            return true;
        }
        if (len < 2) {
            return false;
        }
        i += 2 + len;
    }
    return false;
}

static size_t find_sof_height_offset(const uint8_t *d, size_t n)
{
    size_t i = 2;
    while (i + 4 < n) {
        if (d[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0xD8 || m == 0xD9 || m == 0x00) {
            i += 2;
            continue;
        }
        uint16_t len = (uint16_t)((d[i + 2] << 8) | d[i + 3]);
        if (m >= 0xC0 && m <= 0xC3) {
            return i + 5;
        }
        if (len < 2) {
            return 0;
        }
        i += 2 + len;
    }
    return 0;
}

typedef struct {
    ppa_client_handle_t ppa;
    uint32_t stride;
    jpeg_decoder_handle_t engine;
    uint8_t *in_buf;
    size_t in_alloc;
    uint8_t *out_buf;
    size_t out_alloc;
    uint32_t out_w, out_h;
} vdec_t;

static bool vdec_init(vdec_t *d)
{
    memset(d, 0, sizeof(*d));
    jpeg_decode_engine_cfg_t eng = { .intr_priority = 0, .timeout_ms = 3000 };
    if (jpeg_new_decoder_engine(&eng, &d->engine) != ESP_OK) {
        return false;
    }
    ppa_client_config_t pc = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1,
                               .data_burst_length = PPA_DATA_BURST_LENGTH_128 };
    if (ppa_register_client(&pc, &d->ppa) != ESP_OK) d->ppa = NULL;
    return true;
}

static void vdec_deinit(vdec_t *d)
{
    if (d->ppa) ppa_unregister_client(d->ppa);
    if (d->engine) {
        jpeg_del_decoder_engine(d->engine);
        d->engine = NULL;
    }
    if (d->in_buf) {
        heap_caps_free(d->in_buf);
        d->in_buf = NULL;
    }
    if (d->out_buf) {
        heap_caps_free(d->out_buf);
        d->out_buf = NULL;
    }
}

static bool vdec_reserve(vdec_t *d, size_t len)
{
    if (!len || len > 4u*1024*1024) return false;
    len = (len + 4095u) & ~4095u;
    if (d->in_alloc < len) {
        if (d->in_buf) {
            heap_caps_free(d->in_buf);
            d->in_buf = NULL;
        }
        jpeg_decode_memory_alloc_cfg_t in_cfg = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
        size_t alloc = 0;
        d->in_buf = (uint8_t *)jpeg_alloc_decoder_mem(len, &in_cfg, &alloc);
        if (!d->in_buf) {
            d->in_alloc = 0;
            return false;
        }
        d->in_alloc = alloc;
    }
    return true;
}

static bool vdec_frame(vdec_t *d, const uint8_t *jpg, size_t len, uint32_t *ow, uint32_t *oh)
{
    sof_info_t sof;
    if (!parse_sof(jpg, len, &sof) || sof.width == 0 || sof.height == 0) {
        return false;
    }
    uint32_t w = sof.width, h = sof.height;

    if (h > s_max_height || w > s_max_height * 16 / 9) return false;


    if (((uint64_t)w * h) % 8 != 0) {
        size_t hoff = find_sof_height_offset(d->in_buf, len);
        uint32_t h2 = h & ~7u;
        if (hoff && h2 >= 8) {
            d->in_buf[hoff] = (uint8_t)(h2 >> 8);
            d->in_buf[hoff + 1] = (uint8_t)(h2 & 0xFF);
            h = h2;
        }
        if (((uint64_t)w * h) % 8 != 0) {
            return false;
        }
    }

    uint32_t mcu_w = 8, mcu_h = 8;
    if (sof.nf == 1) {
        mcu_w = 8; mcu_h = 8;
    } else if (sof.h0 == 2 && sof.v0 == 2) {
        mcu_w = 16; mcu_h = 16;
    } else if (sof.h0 == 2 && sof.v0 == 1) {
        mcu_w = 16; mcu_h = 8;
    }
    uint32_t aw = (w + mcu_w - 1) / mcu_w * mcu_w;
    uint32_t ah = (h + mcu_h - 1) / mcu_h * mcu_h;
    uint32_t out_size = aw * ah * 2;
    out_size = (out_size + 127u) & ~127u;

    if (d->out_alloc < out_size) {
        if (d->out_buf) {
            heap_caps_free(d->out_buf);
            d->out_buf = NULL;
        }
        jpeg_decode_memory_alloc_cfg_t out_cfg = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
        size_t alloc = 0;
        d->out_buf = (uint8_t *)jpeg_alloc_decoder_mem(out_size, &out_cfg, &alloc);
        if (!d->out_buf) {
            d->out_alloc = 0;
            return false;
        }
        d->out_alloc = alloc;
    }

    jpeg_decode_cfg_t cfg = {
        .output_format = (sof.nf == 1) ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t got = 0;
    esp_err_t e = jpeg_decoder_process(d->engine, &cfg, d->in_buf, len,
                                       d->out_buf, (uint32_t)d->out_alloc, &got);
    if (e != ESP_OK || got == 0) {
        return false;
    }

    unsigned bpp = sof.nf == 1 ? 1 : 2;
    d->stride = got == w*h*bpp ? w : aw;
    uint32_t span = (h-1)*d->stride + w;
    if (got < span*bpp) return false;
    if (sof.nf == 1) {
        for (uint32_t i = span; i-- > 0;) {
            uint8_t g = d->out_buf[i];
            ((uint16_t *)d->out_buf)[i] = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3);
        }
    }
    d->out_w = w;
    d->out_h = h;
    if (ow) {
        *ow = w;
    }
    if (oh) {
        *oh = h;
    }
    return true;
}

static void scale_rgb565(vdec_t *d, uint32_t sw, uint32_t sh,
                         uint8_t *dst, uint32_t dw, uint32_t dh)
{
    const uint8_t *src = d->out_buf;
    if (d->ppa && !(dw*16 % sw) && !(dh*16 % sh) && dw < sw*64 && dh < sh*64) {
        ppa_srm_oper_config_t op = {
            .in = { .buffer = d->out_buf, .pic_w = d->stride, .pic_h = sh,
                    .block_w = sw, .block_h = sh, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
            .out = { .buffer = dst, .buffer_size = s_fb_alloc_bytes, .pic_w = dw,
                     .pic_h = dh, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
            .scale_x = (float)dw/sw, .scale_y = (float)dh/sh,
            .byte_swap = LV_COLOR_16_SWAP, .mode = PPA_TRANS_MODE_BLOCKING
        };
        if (ppa_do_scale_rotate_mirror(d->ppa, &op) == ESP_OK) return;
        ESP_LOGW(TAG, "MJPEG PPA failed, using CPU");
        ppa_unregister_client(d->ppa);
        d->ppa = NULL;
    }
    uint32_t ystep = (uint32_t)(((uint64_t)sh << 16) / dh);
    uint32_t xstep = (uint32_t)(((uint64_t)sw << 16) / dw);
    uint32_t syf = 0;
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t sy = syf >> 16;
        if (sy >= sh) {
            sy = sh - 1;
        }
        const uint8_t *srow = src + (size_t)sy * d->stride * 2;
        uint8_t *drow = dst + (size_t)y * dw * 2;
        uint32_t sxf = 0;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t sx = sxf >> 16;
            if (sx >= sw) {
                sx = sw - 1;
            }
            const uint8_t *sp = srow + sx * 2;
#if LV_COLOR_16_SWAP
            drow[x * 2] = sp[1];
            drow[x * 2 + 1] = sp[0];
#else
            drow[x * 2] = sp[0];
            drow[x * 2 + 1] = sp[1];
#endif
            sxf += xstep;
        }
        syf += ystep;
    }
}


static int pick_free_buffer(void)
{
    while (!s_stop) {
        xSemaphoreTake(s_fb_mtx, portMAX_DELAY);
        int idx = -1;
        for (int i = 0; i < 3; i++) {
            if (i != s_show_idx && i != s_ready_idx) {
                idx = i;
                break;
            }
        }
        xSemaphoreGive(s_fb_mtx);
        if (idx >= 0) {
            return idx;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return -1;
}

static void publish_frame(int idx, uint32_t w, uint32_t h)
{
    xSemaphoreTake(s_fb_mtx, portMAX_DELAY);
    s_fb_w[idx] = w;
    s_fb_h[idx] = h;
    s_ready_idx = idx;
    s_seq++;
    xSemaphoreGive(s_fb_mtx);
}

bool video_player_poll_frame(const uint8_t **data, uint32_t *w, uint32_t *h, uint32_t *seq)
{
    if (!s_fb_mtx) {
        return false;
    }
    xSemaphoreTake(s_fb_mtx, portMAX_DELAY);
    bool got = (s_ready_idx >= 0 && s_ready_idx != s_show_idx);
    if (got) {
        s_show_idx = s_ready_idx;
        if (data) {
            *data = s_fb[s_show_idx];
        }
        if (w) {
            *w = s_fb_w[s_show_idx];
        }
        if (h) {
            *h = s_fb_h[s_show_idx];
        }
    }
    if (seq) {
        *seq = s_seq;
    }
    xSemaphoreGive(s_fb_mtx);
    return got;
}

/* ---------------- 音频（PCM / MP3） ---------------- */
typedef struct {
    esp_audio_simple_dec_handle_t dec;
    uint8_t *out;
    size_t out_sz;
    uint32_t rate;
    uint8_t ch;
    bool ok;
    bool info_ok;
} adec_t;

static void adec_init(adec_t *a, uint16_t format)
{
    memset(a, 0, sizeof(*a));
    if (format != 0x55) {
        return;   /* 仅 MP3 需要解码器，PCM 直接推 */
    }
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .dec_cfg = NULL,
        .cfg_size = 0,
        .use_frame_dec = false,
    };
    if (esp_audio_simple_dec_open(&cfg, &a->dec) == ESP_AUDIO_ERR_OK) {
        a->ok = true;
    }
    a->out_sz = 16 * 1024;
    a->out = ps_malloc(a->out_sz);
}

static void adec_deinit(adec_t *a)
{
    if (a->dec) {
        esp_audio_simple_dec_close(a->dec);
    }
    if (a->out) {
        free(a->out);
    }
    memset(a, 0, sizeof(*a));
}

static void video_audio_feed(adec_t *a, const uint8_t *data, size_t len,
                             const avi_t *avi)
{
    if (!avi->has_audio || len == 0) {
        return;
    }
    if (avi->audio_format == 1) {
        /* PCM 16bit */
        if (avi->audio_bits != 16 || avi->audio_channels == 0 || avi->audio_rate == 0) {
            return;
        }
        if (!music_bt_connected()) {
            return;
        }
        size_t frames = len / (2 * avi->audio_channels);
        if (frames > 0) {
            music_player_push_pcm((const int16_t *)data, frames,
                                  avi->audio_rate, (uint8_t)avi->audio_channels);
        }
    } else if (avi->audio_format == 0x55 && a->ok && a->out) {
        esp_audio_simple_dec_raw_t raw = { .buffer = (uint8_t *)data, .len = (uint32_t)len, .eos = false };
        while (raw.len > 0) {
            esp_audio_simple_dec_out_t out = { .buffer = a->out, .len = (uint32_t)a->out_sz };
            esp_audio_err_t e = esp_audio_simple_dec_process(a->dec, &raw, &out);
            if (e == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                uint32_t need = out.needed_size ? out.needed_size : (uint32_t)(a->out_sz * 2);
                uint8_t *nb = realloc(a->out, need);
                if (!nb) {
                    break;
                }
                a->out = nb;
                a->out_sz = need;
                continue;
            }
            if (e != ESP_AUDIO_ERR_OK) {
                break;
            }
            if (!a->info_ok && out.decoded_size > 0) {
                esp_audio_simple_dec_info_t info = {0};
                if (esp_audio_simple_dec_get_info(a->dec, &info) == ESP_AUDIO_ERR_OK) {
                    a->rate = info.sample_rate ? info.sample_rate : 44100;
                    a->ch = info.channel ? info.channel : 2;
                } else {
                    a->rate = 44100;
                    a->ch = 2;
                }
                a->info_ok = true;
            }
            if (out.decoded_size > 0 && a->info_ok && music_bt_connected()) {
                size_t frames = out.decoded_size / (2 * a->ch);
                if (frames > 0) {
                    music_player_push_pcm((const int16_t *)a->out, frames, a->rate, a->ch);
                }
            }
            if (raw.consumed == 0) {
                break;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
        }
    }
}


void video_player_set_pause(bool pause)
{
    s_paused = pause;
    music_player_set_pause(pause);
}

void video_player_set_stretch(bool stretch)
{
    s_stretch = stretch;
    ESP_LOGI(TAG, "视频画面模式: %s", stretch ? "拉伸铺满" : "等比适应");
}

void video_player_set_view_size(uint32_t w, uint32_t h)
{
    if (w < 1) {
        w = 1;
    } else if (w > 460) {
        w = 460;
    }
    if (h < 1) {
        h = 1;
    } else if (h > 460) {
        h = 460;
    }
    if (w == s_view_w && h == s_view_h) {
        return;
    }
    s_view_w = w;
    s_view_h = h;
    s_fb_alloc_bytes = VIDEO_FB_ALLOC_BYTES_FOR(w, h);
    ESP_LOGI(TAG, "视频显示区: %ux%u (每帧缓冲上限 %u bytes)", (unsigned)w, (unsigned)h,
             (unsigned)s_fb_alloc_bytes);
}

static void calc_fit(uint32_t sw, uint32_t sh, uint32_t *dw, uint32_t *dh)
{
    if (sw == 0 || sh == 0) {
        *dw = s_view_w;
        *dh = s_view_h;
        return;
    }
    if (s_stretch) {
        *dw = s_view_w;
        *dh = s_view_h;
        return;
    }
    if ((uint64_t)sw * s_view_h > (uint64_t)sh * s_view_w) {
        *dw = s_view_w;
        *dh = (uint32_t)((uint64_t)sh * s_view_w / sw);
    } else {
        *dh = s_view_h;
        *dw = (uint32_t)((uint64_t)sw * s_view_h / sh);
    }
    if (*dw < 1) {
        *dw = 1;
    }
    if (*dh < 1) {
        *dh = 1;
    }
}

bool video_player_is_paused(void)
{
    return s_paused;
}

bool video_player_finished(void)
{
    return s_finished;
}

const char *video_player_error(void)
{
    return s_err;
}

uint32_t video_player_position_ms(void)
{
    return s_pos_ms;
}

uint32_t video_player_duration_ms(void)
{
    return s_dur_ms;
}


/* ================= MP4（H.264 + AAC） ================= */

#define EXT_IO_CACHE (128 * 1024)     /* MP4 读取预读缓存（实验值；回退改回 64KB） */

typedef struct {
    FILE *fp;
    uint8_t *cache;
    uint32_t cache_off;
    uint32_t cache_len;
    uint32_t pos;
    uint32_t fsize;
} ext_io_t;

/* 带 64KB 读缓存的顺序读：extractor 对相邻样本的 fseek 大多命中缓存，减少 SD 小读延迟 */
static int m_ext_read(void *buffer, uint32_t size, void *ctx)
{
    ext_io_t *io = (ext_io_t *)ctx;
    uint8_t *dst = (uint8_t *)buffer;
    uint32_t done = 0;
    while (done < size) {
        if (io->pos >= io->fsize) {
            break;
        }
        if (io->cache_len == 0 || io->pos < io->cache_off ||
            io->pos >= io->cache_off + io->cache_len) {
            uint32_t bstart = io->pos;
            uint32_t blen = io->fsize - bstart;
            if (blen > EXT_IO_CACHE) {
                blen = EXT_IO_CACHE;
            }
            if (fseek(io->fp, (long)bstart, SEEK_SET) != 0) {
                break;
            }
            size_t n = fread(io->cache, 1, blen, io->fp);
            if (n == 0) {
                break;
            }
            io->cache_off = bstart;
            io->cache_len = (uint32_t)n;
        }
        uint32_t avail = io->cache_off + io->cache_len - io->pos;
        uint32_t want = size - done;
        if (want > avail) {
            want = avail;
        }
        memcpy(dst + done, io->cache + (io->pos - io->cache_off), want);
        io->pos += want;
        done += want;
    }
    return (int)done;
}

static int m_ext_seek(uint32_t position, void *ctx)
{
    ext_io_t *io = (ext_io_t *)ctx;
    if (position > io->fsize) {
        return -1;
    }
    io->pos = position;
    return 0;
}

static uint32_t m_ext_size(void *ctx)
{
    return ((ext_io_t *)ctx)->fsize;
}

typedef struct {
    uint32_t width, height, fps, duration_ms;
    bool has_audio;
    uint32_t audio_format;
    uint32_t audio_rate;
    uint16_t audio_ch, audio_bits;
    uint8_t *vspec;
    uint32_t vspec_len;
} mp4_info_t;

static esp_extractor_config_t *make_ext_cfg(FILE *fp, uint8_t mask, ext_io_t **out_io)
{
    ext_io_t *io = calloc(1, sizeof(*io));
    if (!io) {
        return NULL;
    }
    io->fp = fp;
    io->cache = ps_malloc(EXT_IO_CACHE);
    if (!io->cache) {
        free(io);
        return NULL;
    }
    long cur = ftell(fp);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, cur, SEEK_SET);
    io->fsize = (sz > 0) ? (uint32_t)sz : 0;

    esp_extractor_config_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) {
        free(io->cache);
        free(io);
        return NULL;
    }
    cfg->type = ESP_EXTRACTOR_TYPE_MP4;
    cfg->extract_mask = mask;
    cfg->in_read_cb = m_ext_read;
    cfg->in_seek_cb = m_ext_seek;
    cfg->in_size_cb = m_ext_size;
    cfg->in_ctx = io;
    cfg->out_pool_size = 256 * 1024;
    cfg->out_align = 16;
    *out_io = io;
    return cfg;
}

static void mp4_info_fill(esp_extractor_handle_t ext, mp4_info_t *mi)
{
    memset(mi, 0, sizeof(*mi));
    uint16_t vn = 0, an = 0;
    esp_extractor_get_stream_num(ext, ESP_EXTRACTOR_STREAM_TYPE_VIDEO, &vn);
    esp_extractor_get_stream_num(ext, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, &an);
    if (vn > 0) {
        esp_extractor_stream_info_t si;
        if (esp_extractor_get_stream_info(ext, ESP_EXTRACTOR_STREAM_TYPE_VIDEO, 0, &si) == ESP_EXTRACTOR_ERR_OK) {
            mi->width = si.video_info.width;
            mi->height = si.video_info.height;
            mi->fps = si.video_info.fps;
            mi->duration_ms = si.duration;
            mi->vspec = si.spec_info;
            mi->vspec_len = si.spec_info_len;
        }
    }
    if (an > 0) {
        esp_extractor_stream_info_t si;
        if (esp_extractor_get_stream_info(ext, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, 0, &si) == ESP_EXTRACTOR_ERR_OK) {
            mi->has_audio = true;
            mi->audio_format = si.audio_info.format;
            mi->audio_rate = si.audio_info.sample_rate;
            mi->audio_ch = si.audio_info.channel;
            mi->audio_bits = si.audio_info.bits_per_sample;
        }
    }
}

/* 从 avcC (spec_info) 里取 SPS/PPS，拼成 Annex-B 并返回 NAL 长度字段大小 */
static bool mp4_spspps(const mp4_info_t *mi, uint8_t **out, size_t *outlen, int *nal_len_size)
{
    *nal_len_size = 4;
    *out = NULL;
    *outlen = 0;
    if (!mi->vspec || mi->vspec_len < 7 || mi->vspec[0] != 1) {
        return false;
    }
    *nal_len_size = (mi->vspec[4] & 0x03) + 1;
    size_t cap = 4096, len = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        return false;
    }
    size_t p = 5;
    int nsps = mi->vspec[p++] & 0x1F;
    for (int i = 0; i < nsps && p + 2 <= mi->vspec_len; i++) {
        size_t l = ((size_t)mi->vspec[p] << 8) | mi->vspec[p + 1];
        p += 2;
        if (p + l > mi->vspec_len) {
            break;
        }
        if (len + 4 + l > cap) {
            cap = (len + 4 + l) * 2;
            uint8_t *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return false;
            }
            buf = nb;
        }
        buf[len++] = 0; buf[len++] = 0; buf[len++] = 0; buf[len++] = 1;
        memcpy(buf + len, mi->vspec + p, l);
        len += l;
        p += l;
    }
    int npps = (p < mi->vspec_len) ? mi->vspec[p++] : 0;
    for (int i = 0; i < npps && p + 2 <= mi->vspec_len; i++) {
        size_t l = ((size_t)mi->vspec[p] << 8) | mi->vspec[p + 1];
        p += 2;
        if (p + l > mi->vspec_len) {
            break;
        }
        if (len + 4 + l > cap) {
            cap = (len + 4 + l) * 2;
            uint8_t *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return false;
            }
            buf = nb;
        }
        buf[len++] = 0; buf[len++] = 0; buf[len++] = 0; buf[len++] = 1;
        memcpy(buf + len, mi->vspec + p, l);
        len += l;
        p += l;
    }
    *out = buf;
    *outlen = len;
    return len > 0;
}

static bool mp4_to_annexb(const uint8_t *in, size_t inlen, int nalsz,
                          const uint8_t *spspps, size_t spslen,
                          uint8_t **buf, size_t *cap, size_t *outlen)
{
    if (!in || inlen < 3) {
        return false;
    }
    /* 已经是 Annex-B? */
    if (in[0] == 0 && in[1] == 0 && (in[2] == 1 || (inlen > 3 && in[2] == 0 && in[3] == 1))) {
        size_t sc = (in[2] == 1) ? 3 : 4;
        uint8_t ntype = (inlen > sc) ? (in[sc] & 0x1F) : 0;
        size_t need = inlen + ((ntype == 5) ? spslen : 0);
        if (need > *cap) {
            uint8_t *nb = realloc(*buf, need);
            if (!nb) {
                return false;
            }
            *buf = nb;
            *cap = need;
        }
        size_t o = 0;
        if (ntype == 5 && spslen) {
            memcpy(*buf + o, spspps, spslen);
            o += spslen;
        }
        memcpy(*buf + o, in, inlen);
        *outlen = o + inlen;
        return true;
    }
    size_t p = 0, o = 0;
    bool any = false;
    while (p + (size_t)nalsz <= inlen) {
        size_t nlen = 0;
        for (int i = 0; i < nalsz; i++) {
            nlen = (nlen << 8) | in[p + i];
        }
        p += nalsz;
        if (nlen == 0 || p + nlen > inlen) {
            break;
        }
        uint8_t ntype = in[p] & 0x1F;
        size_t need = o + 4 + nlen + ((ntype == 5) ? spslen : 0);
        if (need > *cap) {
            size_t nc = need + 4096;
            uint8_t *nb = realloc(*buf, nc);
            if (!nb) {
                return false;
            }
            *buf = nb;
            *cap = nc;
        }
        if (ntype == 5 && spslen) {
            memcpy(*buf + o, spspps, spslen);
            o += spslen;
        }
        (*buf)[o++] = 0;
        (*buf)[o++] = 0;
        (*buf)[o++] = 0;
        (*buf)[o++] = 1;
        memcpy(*buf + o, in + p, nlen);
        o += nlen;
        p += nlen;
        any = true;
    }
    if (!any) {
        return false;
    }
    *outlen = o;
    return true;
}

static bool mp4_probe(const char *path, uint32_t max_h, video_info_t *out, char *err, size_t errlen)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(err, errlen, "无法打开文件");
        return false;
    }
    ext_io_t *io = NULL;
    esp_extractor_config_t *cfg = make_ext_cfg(fp, ESP_EXTRACT_MASK_AV, &io);
    esp_extractor_handle_t ext = NULL;
    bool ok = false;
    if (!cfg) {
        snprintf(err, errlen, "内存不足");
    } else if (esp_extractor_open(cfg, &ext) != ESP_EXTRACTOR_ERR_OK) {
        snprintf(err, errlen, "无法解析 MP4 文件");
    } else if (esp_extractor_parse_stream(ext) != ESP_EXTRACTOR_ERR_OK) {
        snprintf(err, errlen, "解析 MP4 流信息失败");
    } else {
        mp4_info_t mi;
        mp4_info_fill(ext, &mi);
        uint32_t max_w = max_h * 16 / 9;
        if (mi.width == 0 || mi.height == 0) {
            snprintf(err, errlen, "MP4 中没有视频流");
        } else if (mi.width > max_w || mi.height > max_h) {
            snprintf(err, errlen, "分辨率 %lux%lu 超过限制 %luP，请切换分辨率上限",
                     (unsigned long)mi.width, (unsigned long)mi.height, (unsigned long)max_h);
        } else {
            uint8_t profile = 0;
            if (mi.vspec && mi.vspec_len >= 4 && mi.vspec[0] == 1) {
                profile = mi.vspec[1];
            }
            if (profile != 0 && profile != 66) {
                snprintf(err, errlen,
                         "MP4 仅支持 H.264 Constrained Baseline（当前 profile %u）\\n"
                         "请用 ffmpeg 转换：-c:v libx264 -profile:v baseline -level 3.0",
                         (unsigned)profile);
            } else {
                if (out) {
                    memset(out, 0, sizeof(*out));
                    out->width = mi.width;
                    out->height = mi.height;
                    out->fps_x100 = mi.fps * 100;
                    out->duration_ms = mi.duration_ms;
                    out->audio_rate = mi.audio_rate;
                    out->audio_channels = mi.audio_ch;
                    out->audio_bits = mi.audio_bits;
                    out->audio_format = (mi.audio_format == ESP_EXTRACTOR_AUDIO_FORMAT_AAC) ? 2 : 1;
                    out->has_audio = mi.has_audio;
                }
                ok = true;
            }
        }
    }
    if (ext) {
        esp_extractor_close(ext);
    }
    free(cfg);
    if (io) {
        free(io->cache);
        free(io);
    }
    fclose(fp);
    return ok;
}

static int32_t s_ytab[256], s_rvtab[256], s_gutab[256], s_gvtab[256], s_butab[256];
static uint8_t s_cltab[1280];
static bool s_lut_ready = false;

static void mp4_lut_init(void)
{
    for (int i = 0; i < 256; i++) {
        s_ytab[i] = 298 * (i - 16) + 128;
        s_rvtab[i] = 409 * (i - 128);
        s_gutab[i] = -100 * (i - 128);
        s_gvtab[i] = -208 * (i - 128);
        s_butab[i] = 516 * (i - 128);
    }
    for (int i = 0; i < 1280; i++) {
        int v = i - 512;
        s_cltab[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    s_lut_ready = true;
}

static void mp4_i420_to_rgb565(const uint8_t *yuv, uint32_t sw, uint32_t sh,
                               uint32_t vw, uint32_t vh,
                               uint8_t *dst, uint32_t dw, uint32_t dh)
{
    if (!s_lut_ready) {
        mp4_lut_init();
    }
    if (vw == 0 || vh == 0) {
        vw = sw;
        vh = sh;
    }
    if (vw > sw) {
        vw = sw;
    }
    if (vh > sh) {
        vh = sh;
    }
    const uint8_t *yp = yuv;
    const uint8_t *up = yuv + (size_t)sw * sh;
    const uint8_t *vp = up + (size_t)(sw >> 1) * (sh >> 1);
    uint32_t xstep = (uint32_t)(((uint64_t)vw << 16) / dw);
    uint32_t ystep = (uint32_t)(((uint64_t)vh << 16) / dh);
    uint32_t syf = 0;
    uint32_t cw = sw >> 1;

    /* 1:1 快速路径（源可见尺寸==目标尺寸，如 460x258->460x258）：
       无缩放；每两个目标像素共用一次色度查表 */
    if (vw == dw && vh == dh) {
        for (uint32_t y = 0; y < dh; y++) {
            const uint8_t *yrow = yp + (size_t)y * sw;
            const uint8_t *urow = up + (size_t)(y >> 1) * cw;
            const uint8_t *vrow = vp + (size_t)(y >> 1) * cw;
            uint8_t *drow = dst + (size_t)y * dw * 2;
            uint32_t x = 0;
            for (; x + 1 < dw; x += 2) {
                int u = urow[x >> 1];
                int v = vrow[x >> 1];
                int yt0 = s_ytab[yrow[x]];
                int yt1 = s_ytab[yrow[x + 1]];
                int r0 = s_cltab[((yt0 + s_rvtab[v]) >> 8) + 512];
                int g0 = s_cltab[((yt0 + s_gutab[u] + s_gvtab[v]) >> 8) + 512];
                int b0 = s_cltab[((yt0 + s_butab[u]) >> 8) + 512];
                int r1 = s_cltab[((yt1 + s_rvtab[v]) >> 8) + 512];
                int g1 = s_cltab[((yt1 + s_gutab[u] + s_gvtab[v]) >> 8) + 512];
                int b1 = s_cltab[((yt1 + s_butab[u]) >> 8) + 512];
                uint16_t c0 = (uint16_t)(((r0 >> 3) << 11) | ((g0 >> 2) << 5) | (b0 >> 3));
                uint16_t c1 = (uint16_t)(((r1 >> 3) << 11) | ((g1 >> 2) << 5) | (b1 >> 3));
#if LV_COLOR_16_SWAP
                drow[x * 2] = (uint8_t)(c0 >> 8);
                drow[x * 2 + 1] = (uint8_t)c0;
                drow[x * 2 + 2] = (uint8_t)(c1 >> 8);
                drow[x * 2 + 3] = (uint8_t)c1;
#else
                drow[x * 2] = (uint8_t)c0;
                drow[x * 2 + 1] = (uint8_t)(c0 >> 8);
                drow[x * 2 + 2] = (uint8_t)c1;
                drow[x * 2 + 3] = (uint8_t)(c1 >> 8);
#endif
            }
            if (x < dw) {
                int u = urow[x >> 1];
                int v = vrow[x >> 1];
                int yt = s_ytab[yrow[x]];
                int r = s_cltab[((yt + s_rvtab[v]) >> 8) + 512];
                int g = s_cltab[((yt + s_gutab[u] + s_gvtab[v]) >> 8) + 512];
                int b = s_cltab[((yt + s_butab[u]) >> 8) + 512];
                uint16_t c = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
#if LV_COLOR_16_SWAP
                drow[x * 2] = (uint8_t)(c >> 8);
                drow[x * 2 + 1] = (uint8_t)c;
#else
                drow[x * 2] = (uint8_t)c;
                drow[x * 2 + 1] = (uint8_t)(c >> 8);
#endif
            }
        }
        return;
    }

    for (uint32_t y = 0; y < dh; y++) {
        uint32_t sy = syf >> 16;
        if (sy >= vh) {
            sy = vh - 1;
        }
        const uint8_t *yrow = yp + (size_t)sy * sw;
        const uint8_t *urow = up + (size_t)(sy >> 1) * cw;
        const uint8_t *vrow = vp + (size_t)(sy >> 1) * cw;
        uint8_t *drow = dst + (size_t)y * dw * 2;
        uint32_t sxf = 0;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t sx = sxf >> 16;
            if (sx >= vw) {
                sx = vw - 1;
            }
            int yt = s_ytab[yrow[sx]];
            int u = urow[sx >> 1];
            int v = vrow[sx >> 1];
            int r = s_cltab[((yt + s_rvtab[v]) >> 8) + 512];
            int g = s_cltab[((yt + s_gutab[u] + s_gvtab[v]) >> 8) + 512];
            int b = s_cltab[((yt + s_butab[u]) >> 8) + 512];
            uint16_t c = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
#if LV_COLOR_16_SWAP
            drow[x * 2] = (uint8_t)(c >> 8);
            drow[x * 2 + 1] = (uint8_t)c;
#else
            drow[x * 2] = (uint8_t)c;
            drow[x * 2 + 1] = (uint8_t)(c >> 8);
#endif
            sxf += xstep;
        }
        syf += ystep;
    }
}

/* ---------------- PPA 硬件色彩转换（I420 -> OUYY_EVYY -> RGB565） ---------------- */

/*
 * S31 PPA 的 YUV420 内存布局（TRM Table 22.5-1）：
 *   奇数行：U Y0 Y1 | U Y2 Y3 | ...
 *   偶数行：V Y0 Y1 | V Y2 Y3 | ...
 * 每两个输出行构成一组，奇数行在前、偶数行在后。
 * tinyH264 输出是 I420 平面，需要先重排成上述布局。
 */
static bool ppa_pack_i420(const uint8_t *yuv, uint32_t sw, uint32_t sh,
                          uint32_t vw, uint32_t vh, uint8_t *dst)
{
    if ((sw | sh | vw | vh) & 1u) {
        return false;
    }
    const uint8_t *yp = yuv;
    const uint8_t *up = yuv + (size_t)sw * sh;
    const uint8_t *vp = up + (size_t)(sw >> 1) * (sh >> 1);
    const uint32_t cw = sw >> 1;
    uint8_t *o = dst;
    for (uint32_t y = 0; y < vh; y += 2) {
        const uint8_t *yt = yp + (size_t)y * sw;
        const uint8_t *yb = yt + sw;
        const uint8_t *ur = up + (size_t)(y >> 1) * cw;
        const uint8_t *vr = vp + (size_t)(y >> 1) * cw;
        /* 奇数行：U Y0 Y1 ... */
        for (uint32_t x = 0; x < vw; x += 2) {
            o[0] = ur[x >> 1];
            o[1] = yt[x];
            o[2] = yt[x + 1];
            o += 3;
        }
        /* 偶数行：V Y0 Y1 ... */
        for (uint32_t x = 0; x < vw; x += 2) {
            o[0] = vr[x >> 1];
            o[1] = yb[x];
            o[2] = yb[x + 1];
            o += 3;
        }
    }
    return true;
}

/* PPA 输出是小端 RGB565；LVGL 当前打开了 LV_COLOR_16_SWAP，需要逐像素交换字节 */
static void rgb565_fix_endian(uint8_t *buf, size_t pixels)
{
#if LV_COLOR_16_SWAP
    uint32_t *w = (uint32_t *)buf;
    size_t pairs = pixels >> 1;
    for (size_t i = 0; i < pairs; i++) {
        uint32_t v = w[i];
        w[i] = ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
    }
    if (pixels & 1u) {
        uint8_t *q = buf + (pairs << 2);
        uint8_t t = q[0];
        q[0] = q[1];
        q[1] = t;
    }
#else
    (void)buf;
    (void)pixels;
#endif
}

static uint32_t ppa_align_up(uint32_t n)
{
    return (n + (VIDEO_PPA_ALIGN - 1)) & ~(VIDEO_PPA_ALIGN - 1);
}

#if VIDEO_PPA_SELFTEST
static uint16_t lv_read_rgb565(const uint8_t *p)
{
#if LV_COLOR_16_SWAP
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
#else
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
#endif
}

/*
 * 一次性自测：同一帧 I420 分别走 CPU 转换和 PPA 转换，比较每种颜色的最大/平均误差，
 * 同时测量两种路径的耗时。用于接入播放前确认 PPA 布局、字节序和收益。
 */
static void ppa_selftest(void)
{
    const uint32_t vw = 460, vh = 258;
    const uint32_t sw = 464, sh = 272;
    const size_t yuv_bytes = (size_t)sw * sh + 2u * (size_t)(sw >> 1) * (sh >> 1);
    const uint32_t packed_alloc = ppa_align_up(vw * vh * 3u / 2u);
    const uint32_t rgb_alloc = ppa_align_up(vw * vh * 2u);

    uint8_t *yuv = heap_caps_malloc(yuv_bytes, MALLOC_CAP_SPIRAM);
    uint8_t *packed = heap_caps_aligned_alloc(VIDEO_PPA_ALIGN, packed_alloc,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    uint8_t *cpu = heap_caps_aligned_alloc(VIDEO_PPA_ALIGN, rgb_alloc,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    uint8_t *ppa = heap_caps_aligned_alloc(VIDEO_PPA_ALIGN, rgb_alloc,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    ppa_client_handle_t client = NULL;
    esp_err_t ret = ESP_OK;

    if (!yuv || !packed || !cpu || !ppa) {
        ESP_LOGE(TAG, "PPA selftest: 缓冲分配失败 yuv=%p packed=%p cpu=%p ppa=%p",
                 yuv, packed, cpu, ppa);
        goto done;
    }

    memset(yuv, 128, yuv_bytes);
    uint8_t *yp = yuv;
    uint8_t *up = yuv + (size_t)sw * sh;
    uint8_t *vp = up + (size_t)(sw >> 1) * (sh >> 1);
    const uint32_t cw = sw >> 1;
    for (uint32_t y = 0; y < vh; y++) {
        uint8_t *yr = yp + (size_t)y * sw;
        for (uint32_t x = 0; x < vw; x++) {
            yr[x] = (uint8_t)(32 + ((x * 3u + y * 5u) % 180u));
        }
    }
    for (uint32_t by = 0; by < vh / 2; by++) {
        for (uint32_t bx = 0; bx < vw / 2; bx++) {
            up[(size_t)by * cw + bx] = (uint8_t)(32 + ((bx * 17u + by * 11u) % 160u));
            vp[(size_t)by * cw + bx] = (uint8_t)(32 + ((bx * 7u + by * 23u) % 160u));
        }
    }

    ppa_client_config_t pc = {0};
    pc.oper_type = PPA_OPERATION_SRM;
    pc.max_pending_trans_num = 1;
    pc.data_burst_length = PPA_DATA_BURST_LENGTH_128;
    ret = ppa_register_client(&pc, &client);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "PPA selftest: 注册客户端失败: %s", esp_err_to_name(ret));
        goto done;
    }

    if (!ppa_pack_i420(yuv, sw, sh, vw, vh, packed)) {
        ESP_LOGE(TAG, "PPA selftest: I420 重排失败");
        goto done;
    }

    ppa_srm_oper_config_t cfg = {0};
    cfg.in.buffer = packed;
    cfg.in.pic_w = vw;
    cfg.in.pic_h = vh;
    cfg.in.block_w = vw;
    cfg.in.block_h = vh;
    cfg.in.block_offset_x = 0;
    cfg.in.block_offset_y = 0;
    cfg.in.srm_cm = PPA_SRM_COLOR_MODE_YUV420;
    cfg.in.yuv_range = PPA_COLOR_RANGE_LIMIT;
    cfg.in.yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601;
    cfg.out.buffer = ppa;
    cfg.out.buffer_size = rgb_alloc;
    cfg.out.pic_w = vw;
    cfg.out.pic_h = vh;
    cfg.out.block_offset_x = 0;
    cfg.out.block_offset_y = 0;
    cfg.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    cfg.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    cfg.scale_x = 1.0f;
    cfg.scale_y = 1.0f;
    cfg.mode = PPA_TRANS_MODE_BLOCKING;

    ret = ppa_do_scale_rotate_mirror(client, &cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "PPA selftest: 转换失败: %s", esp_err_to_name(ret));
        goto done;
    }
    rgb565_fix_endian(ppa, (size_t)vw * vh);
    mp4_i420_to_rgb565(yuv, sw, sh, vw, vh, cpu, vw, vh);

    const size_t npix = (size_t)vw * vh;
    uint32_t sum = 0;
    uint32_t big = 0;
    int maxd = 0;
    size_t worst = 0;
    uint16_t worst_cpu = 0, worst_ppa = 0;
    for (size_t i = 0; i < npix; i++) {
        uint16_t vc = lv_read_rgb565(cpu + i * 2);
        uint16_t vp = lv_read_rgb565(ppa + i * 2);
        int rc = (vc >> 11) & 0x1F, gc = (vc >> 5) & 0x3F, bc = vc & 0x1F;
        int rp = (vp >> 11) & 0x1F, gp = (vp >> 5) & 0x3F, bp = vp & 0x1F;
        int dr = abs(((rc << 3) | (rc >> 2)) - ((rp << 3) | (rp >> 2)));
        int dg = abs(((gc << 2) | (gc >> 4)) - ((gp << 2) | (gp >> 4)));
        int db = abs(((bc << 3) | (bc >> 2)) - ((bp << 3) | (bp >> 2)));
        int md = dr > dg ? dr : dg;
        if (db > md) {
            md = db;
        }
        sum += (uint32_t)(dr + dg + db);
        if (md > maxd) {
            maxd = md;
            worst = i;
            worst_cpu = vc;
            worst_ppa = vp;
        }
        if (md > 16) {
            big++;
        }
    }
    uint32_t mean10 = (uint32_t)(((uint64_t)sum * 10u) / (npix * 3u));
    ESP_LOGI(TAG, "PPA selftest: diff mean8x10=%lu max8=%d big=%lu/%lu worst@%lu cpu=0x%04x ppa=0x%04x",
             (unsigned long)mean10, maxd, (unsigned long)big, (unsigned long)npix,
             (unsigned long)worst, worst_cpu, worst_ppa);

    const int iters = 8;
    int64_t t_cpu = 0, t_pack = 0, t_csc = 0, t_swap = 0;
    for (int i = 0; i < iters; i++) {
        int64_t t0 = esp_timer_get_time();
        mp4_i420_to_rgb565(yuv, sw, sh, vw, vh, cpu, vw, vh);
        t_cpu += esp_timer_get_time() - t0;
    }
    for (int i = 0; i < iters; i++) {
        int64_t t0 = esp_timer_get_time();
        ppa_pack_i420(yuv, sw, sh, vw, vh, packed);
        int64_t t1 = esp_timer_get_time();
        ret = ppa_do_scale_rotate_mirror(client, &cfg);
        int64_t t2 = esp_timer_get_time();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "PPA selftest: 计时转换失败: %s", esp_err_to_name(ret));
            break;
        }
        rgb565_fix_endian(ppa, npix);
        int64_t t3 = esp_timer_get_time();
        t_pack += t1 - t0;
        t_csc += t2 - t1;
        t_swap += t3 - t2;
    }
    ESP_LOGI(TAG, "PPA selftest: CPU=%lldus PPA=%lldus (pack=%lldus csc=%lldus swap=%lldus)",
             (long long)(t_cpu / iters),
             (long long)((t_pack + t_csc + t_swap) / iters),
             (long long)(t_pack / iters),
             (long long)(t_csc / iters),
             (long long)(t_swap / iters));

done:
    if (client) {
        ppa_unregister_client(client);
    }
    if (yuv) {
        heap_caps_free(yuv);
    }
    if (packed) {
        heap_caps_free(packed);
    }
    if (cpu) {
        heap_caps_free(cpu);
    }
    if (ppa) {
        heap_caps_free(ppa);
    }
}
#endif

/* ---------- MP4 音频独立任务（与视频解码解耦） ---------- */
// The Wi-Fi and BT controller tasks run on Core 0. Don't put a decoder
// synchronisation barrier on that core when both radios are active.
static bool s_isolate_decoder;
h264bsd_hd_t __real_h264bsdAlloc(h264bsd_cfg_t *cfg);
h264bsd_hd_t __wrap_h264bsdAlloc(h264bsd_cfg_t *cfg)
{
    h264bsd_cfg_t policy = *cfg;
    policy.dualTaskEnable = s_isolate_decoder ? 0 : 1;
    policy.dualTaskCore = 1;
    ESP_LOGI(TAG, "H264 workers=%u main=%d", (unsigned)policy.dualTaskEnable + 1, xPortGetCoreID());
    return __real_h264bsdAlloc(&policy);
}

static volatile bool s_mp4_audio_stop = true;
static TaskHandle_t s_mp4_audio_task = NULL;
static volatile bool s_audio_ready = false;   /* 音频任务已完成打开/seek/解码器初始化 */
static volatile bool s_audio_go = true;       /* 允许音频任务开始推送 PCM（seek 时等视频到目标点） */

static void mp4_audio_task(void *arg)
{
    (void)arg;
    FILE *fp = fopen(s_play_path, "rb");
    if (!fp) {
        goto out;
    }
    ext_io_t *io = NULL;
    esp_extractor_config_t *cfg = make_ext_cfg(fp, ESP_EXTRACT_MASK_AUDIO, &io);
    esp_extractor_handle_t ext = NULL;
    esp_audio_dec_handle_t adec = NULL;
    uint8_t *pcm = NULL;
    size_t pcmcap = 0;
    if (!cfg) {
        goto done_fp;
    }
    if (esp_extractor_open(cfg, &ext) != ESP_EXTRACTOR_ERR_OK ||
        esp_extractor_parse_stream(ext) != ESP_EXTRACTOR_ERR_OK) {
        goto done_clean;
    }
    uint16_t an = 0;
    if (esp_extractor_get_stream_num(ext, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, &an) != ESP_EXTRACTOR_ERR_OK ||
        an == 0) {
        goto done_clean;
    }
    esp_extractor_stream_info_t si;
    if (esp_extractor_get_stream_info(ext, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, 0, &si) != ESP_EXTRACTOR_ERR_OK) {
        goto done_clean;
    }
    if (s_seek_ms > 0) {
        if (esp_extractor_seek(ext, s_seek_ms) != ESP_EXTRACTOR_ERR_OK) {
            ESP_LOGW(TAG, "MP4 音频 seek 到 %lu ms 失败", (unsigned long)s_seek_ms);
        }
    }
    uint32_t afmt = si.audio_info.format;
    uint32_t arate = si.audio_info.sample_rate;
    uint16_t ach = si.audio_info.channel;
    ESP_LOGI(TAG, "MP4 音频任务: fmt=%lu rate=%lu ch=%u",
             (unsigned long)afmt, (unsigned long)arate, ach);
    if (afmt == ESP_EXTRACTOR_AUDIO_FORMAT_AAC) {
        esp_aac_dec_cfg_t acfg = {
            .sample_rate = (int32_t)arate,
            .channel = (uint8_t)ach,
            .bits_per_sample = 16,
            .no_adts_header = false,   /* extractor 输出的 AAC 帧带 ADTS 头 */
            .aac_plus_enable = false,
        };
        esp_audio_dec_cfg_t dc = {
            .type = ESP_AUDIO_TYPE_AAC,
            .cfg = &acfg,
            .cfg_sz = sizeof(acfg),
        };
        if (esp_audio_dec_open(&dc, &adec) != ESP_AUDIO_ERR_OK) {
            ESP_LOGW(TAG, "AAC 解码器打开失败");
            adec = NULL;
        }
    }
    if (!adec) {
        goto done_clean;
    }
    pcm = malloc(16384);
    pcmcap = pcm ? 16384 : 0;
    if (!pcm) {
        goto done_clean;
    }
    s_audio_ready = true;
    while (s_audio_go == false && !s_stop && !s_mp4_audio_stop) {
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    uint32_t dbg_af = 0;

    while (!s_stop && !s_mp4_audio_stop) {
        if (!music_bt_connected()) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        esp_extractor_frame_info_t fr = {0};
        esp_extractor_err_t er = esp_extractor_read_frame(ext, &fr);
        if (er == ESP_EXTRACTOR_ERR_EOS) {
            break;
        }
        if (er == ESP_EXTRACTOR_ERR_WAITING_OUTPUT) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (er != ESP_EXTRACTOR_ERR_OK) {
            ESP_LOGW(TAG, "MP4 音频读帧失败: %d", (int)er);
            break;
        }
        if (fr.stream_type == ESP_EXTRACTOR_STREAM_TYPE_AUDIO && fr.frame_size > 0) {
            esp_audio_dec_in_raw_t raw = {
                .buffer = fr.frame_buffer,
                .len = fr.frame_size,
            };
            while (raw.len > 0 && !s_stop && !s_mp4_audio_stop) {
                esp_audio_dec_out_frame_t out = { .buffer = pcm, .len = (uint32_t)pcmcap };
                esp_audio_err_t ae = esp_audio_dec_process(adec, &raw, &out);
                if (ae == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                    uint32_t need = out.needed_size ? out.needed_size : (uint32_t)(pcmcap * 2);
                    uint8_t *nb = realloc(pcm, need);
                    if (!nb) {
                        break;
                    }
                    pcm = nb;
                    pcmcap = need;
                    continue;
                }
                if (ae != ESP_AUDIO_ERR_OK) {
                    break;
                }
                if (out.decoded_size > 0) {
                    esp_audio_dec_info_t info = {0};
                    esp_audio_dec_get_info(adec, &info);
                    uint32_t rate = info.sample_rate ? info.sample_rate : arate;
                    uint8_t ch = info.channel ? (uint8_t)info.channel : (uint8_t)ach;
                    if (ch == 0) {
                        ch = 2;
                    }
                    size_t frames = out.decoded_size / (2 * ch);
                    if (frames) {
                        music_player_push_pcm((const int16_t *)pcm, frames, rate, ch);
                    }
                }
                if (raw.consumed == 0) {
                    break;
                }
                raw.buffer += raw.consumed;
                raw.len -= raw.consumed;
            }
        }
        if ((++dbg_af % 100) == 0) {
            ESP_LOGD(TAG, "MP4 音频: frames=%lu pts=%lums buf=%lu",
                     (unsigned long)dbg_af, (unsigned long)fr.pts,
                     (unsigned long)music_player_buffer_bytes());
        }
        esp_extractor_release_frame(ext, &fr);
        // Bound the lead of both queued and already consumed 44.1 kHz stereo PCM.
        // The seek point is absolute, the A2DP sample counter starts at zero.
        while (!s_stop && !s_mp4_audio_stop && music_bt_connected()) {
            uint32_t buffered = music_player_buffer_bytes();
            int64_t audio_end = (int64_t)s_seek_ms + music_player_position_ms()
                              + (int64_t)buffered * 1000 / (44100 * 4);
            if (buffered < 110000 && audio_end - s_pos_ms <= 220) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }

done_clean:
    if (adec) {
        esp_audio_dec_close(adec);
    }
    if (ext) {
        esp_extractor_close(ext);
    }
    free(cfg);
    if (io) {
        free(io->cache);
        free(io);
    }
    free(pcm);
done_fp:
    fclose(fp);
out:
    /* 正常/失败退出都标记就绪，避免视频首帧因没有音频流而白等 */
    s_audio_ready = true;
    s_mp4_audio_task = NULL;
    vTaskDelete(NULL);
}

static void mp4_worker(void *arg)
{
    (void)arg;
    s_finished = false;
    s_pos_ms = s_seek_ms;
    ESP_LOGI(TAG, "MP4 H264 worker Core%d", xPortGetCoreID());
    // The controller can report congestion on every transmitted audio packet.
    // Avoid synchronous UART writes from its callbacks during video, restore on exit.
    esp_log_level_t old_l2cap_level = esp_log_level_get("BT_L2CAP");
    esp_log_level_set("BT_L2CAP", ESP_LOG_NONE);

    FILE *fp = fopen(s_play_path, "rb");
    if (!fp) {
        snprintf(s_err, sizeof(s_err), "无法打开文件");
        goto done;
    }

    ext_io_t *io = NULL;
    esp_extractor_config_t *cfg = make_ext_cfg(fp, ESP_EXTRACT_MASK_VIDEO, &io);
    esp_extractor_handle_t ext = NULL;
    esp_h264_dec_handle_t hdec = NULL;
    uint8_t *spspps = NULL;
    size_t spspps_len = 0;
    uint8_t *hbuf = NULL;
    size_t hcap = 0;
    int nalsz = 4;
    ppa_client_handle_t ppa_client = NULL;
    uint8_t *ppa_packed = NULL;
    ppa_srm_oper_config_t ppa_cfg = {0};
    bool ppa_ready = false;

    if (!cfg) {
        snprintf(s_err, sizeof(s_err), "内存不足");
        goto done_fp;
    }
    if (esp_extractor_open(cfg, &ext) != ESP_EXTRACTOR_ERR_OK) {
        snprintf(s_err, sizeof(s_err), "无法打开 MP4 提取器");
        goto done_clean;
    }
    if (esp_extractor_parse_stream(ext) != ESP_EXTRACTOR_ERR_OK) {
        snprintf(s_err, sizeof(s_err), "解析 MP4 流信息失败");
        goto done_clean;
    }
    if (s_seek_ms > 0) {
        if (esp_extractor_seek(ext, s_seek_ms) != ESP_EXTRACTOR_ERR_OK) {
            ESP_LOGW(TAG, "MP4 视频 seek 到 %lu ms 失败", (unsigned long)s_seek_ms);
        }
    }

    mp4_info_t mi;
    mp4_info_fill(ext, &mi);
    if (mi.width == 0 || mi.height == 0) {
        snprintf(s_err, sizeof(s_err), "MP4 中没有视频流");
        goto done_clean;
    }
    uint32_t max_w = s_max_height * 16 / 9;
    if (mi.width > max_w || mi.height > s_max_height) {
        snprintf(s_err, sizeof(s_err), "分辨率超限");
        goto done_clean;
    }

    uint32_t dw = 0, dh = 0;
    calc_fit(mi.width, mi.height, &dw, &dh);
    s_dur_ms = mi.duration_ms;

    mp4_spspps(&mi, &spspps, &spspps_len, &nalsz);

    ESP_LOGI(TAG, "Before H264: internal=%uKB largest=%uKB",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
    esp_h264_dec_cfg_t dcfg = { .pic_type = ESP_H264_RAW_FMT_I420 };
    if (esp_h264_dec_sw_new(&dcfg, &hdec) != ESP_H264_ERR_OK) {
        snprintf(s_err, sizeof(s_err), "H.264 解码器创建失败");
        hdec = NULL;
        goto done_clean;
    }
    if (esp_h264_dec_open(hdec) != ESP_H264_ERR_OK) {
        snprintf(s_err, sizeof(s_err), "H.264 解码器打开失败");
        goto done_clean;
    }
    esp_h264_dec_param_sw_handle_t hparam = NULL;
    esp_h264_dec_sw_get_param_hd(hdec, &hparam);

    ESP_LOGI(TAG, "MP4 开始播放: %s %lux%lu @%lufps（音频由独立任务解码）",
             s_play_path, (unsigned long)mi.width, (unsigned long)mi.height,
             (unsigned long)mi.fps);

    music_player_begin_stream();

    s_mp4_audio_stop = false;
    s_audio_ready = false;
    /* 首次打开和 seek 统一处理：音频先初始化但不出声，等视频到首帧/目标帧后再一起起播。
     * 大文件首帧解码较慢，若在这里提前放行音频，会出现明显的音画不同步。 */
    s_audio_go = false;
    bool seek_go_done = false;
    if (xTaskCreate(mp4_audio_task, "mp4_aud", 6144, NULL, 7, &s_mp4_audio_task) != pdPASS) {
        ESP_LOGW(TAG, "MP4 音频任务创建失败");
        s_mp4_audio_task = NULL;
        s_audio_ready = true;
    }

    /* PPA 只在 16:9/4:3 等正好 1:1 显示（480P 以内）时启用；否则保持 CPU 缩放路径。
     * PPA 输入是打包的 YUV420，必须先把 tinyH264 的 I420 平面重排过去。 */
    bool ppa_eligible = !s_stretch && dw == mi.width && dh == mi.height &&
                        mi.width >= 2 && mi.height >= 2 &&
                        (mi.width & 1u) == 0 && (mi.height & 1u) == 0;
    if (ppa_eligible) {
        uint32_t packed_bytes = ppa_align_up(mi.width * mi.height * 3u / 2u);
        ppa_packed = heap_caps_aligned_alloc(VIDEO_PPA_ALIGN, packed_bytes,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        if (!ppa_packed) {
            ESP_LOGW(TAG, "MP4 PPA 输入缓冲分配失败，回退 CPU 色彩转换");
        }
    }
    if (ppa_packed) {
        ppa_client_config_t pc = {0};
        pc.oper_type = PPA_OPERATION_SRM;
        pc.max_pending_trans_num = 1;
        pc.data_burst_length = PPA_DATA_BURST_LENGTH_128;
        esp_err_t pe = ppa_register_client(&pc, &ppa_client);
        if (pe != ESP_OK) {
            ESP_LOGW(TAG, "MP4 PPA 客户端注册失败(%s)，回退 CPU 色彩转换", esp_err_to_name(pe));
            ppa_client = NULL;
        }
    }
    if (ppa_packed && ppa_client) {
        memset(&ppa_cfg, 0, sizeof(ppa_cfg));
        ppa_cfg.in.buffer = ppa_packed;
        ppa_cfg.in.pic_w = mi.width;
        ppa_cfg.in.pic_h = mi.height;
        ppa_cfg.in.block_w = mi.width;
        ppa_cfg.in.block_h = mi.height;
        ppa_cfg.in.block_offset_x = 0;
        ppa_cfg.in.block_offset_y = 0;
        ppa_cfg.in.srm_cm = PPA_SRM_COLOR_MODE_YUV420;
        ppa_cfg.in.yuv_range = PPA_COLOR_RANGE_LIMIT;
        ppa_cfg.in.yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601;
        ppa_cfg.out.pic_w = mi.width;
        ppa_cfg.out.pic_h = mi.height;
        ppa_cfg.out.block_offset_x = 0;
        ppa_cfg.out.block_offset_y = 0;
        ppa_cfg.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        ppa_cfg.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
        ppa_cfg.scale_x = 1.0f;
        ppa_cfg.scale_y = 1.0f;
        ppa_cfg.mode = PPA_TRANS_MODE_BLOCKING;
        ppa_ready = true;
        ESP_LOGI(TAG, "MP4 PPA 色彩转换已启用: %lux%lu",
                 (unsigned long)mi.width, (unsigned long)mi.height);
    } else if (ppa_packed) {
        heap_caps_free(ppa_packed);
        ppa_packed = NULL;
    }

    int64_t start_us = esp_timer_get_time();
    int64_t pause_shift = 0;
    uint32_t last_vpts = 0;
    uint32_t dbg_vf = 0;
    int64_t t_read = 0, t_h264 = 0, t_conv = 0;
    int64_t dbg_last_wall = start_us;
    /* 性能统计窗口（每 60 个输入视频帧输出一行，按需/仅在落后时提示） */
    uint32_t dbg_in = 0;
    uint32_t dbg_conv = 0;
    uint32_t dbg_ppa = 0;
    uint32_t dbg_drop = 0;
    uint32_t dbg_drop_total = 0;
    bool dropped_previous = false;
    uint32_t prev_audio_ms = 0;
    int64_t last_audio_tick = 0;
    int64_t av_delta_ms = 0, last_lag_us = 0;

    while (!s_stop) {
        if (s_paused) {
            int64_t p0 = esp_timer_get_time();
            while (s_paused && !s_stop) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            pause_shift += esp_timer_get_time() - p0;
            continue;
        }
        int64_t t_r0 = esp_timer_get_time();
        int64_t frame_read_us = 0;
        esp_extractor_frame_info_t fr = {0};
        esp_extractor_err_t er = esp_extractor_read_frame(ext, &fr);
        frame_read_us = esp_timer_get_time() - t_r0;
        t_read += frame_read_us;
        if (er == ESP_EXTRACTOR_ERR_EOS) {
            break;
        }
        if (er == ESP_EXTRACTOR_ERR_WAITING_OUTPUT) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (er != ESP_EXTRACTOR_ERR_OK) {
            ESP_LOGW(TAG, "读取 MP4 帧失败: %d", (int)er);
            break;
        }

        if (fr.stream_type == ESP_EXTRACTOR_STREAM_TYPE_VIDEO) {
            dbg_in++;
            int64_t h264_frame_start = t_h264;
            size_t alen = 0;
            if (mp4_to_annexb(fr.frame_buffer, fr.frame_size, nalsz, spspps, spspps_len, &hbuf, &hcap, &alen)) {
                esp_h264_dec_in_frame_t in = {
                    .raw_data.buffer = hbuf,
                    .raw_data.len = (uint32_t)alen,
                };
                while (in.raw_data.len > 0 && !s_stop) {
                    esp_h264_dec_out_frame_t out = {0};
                    int64_t t_h0 = esp_timer_get_time();
                    esp_h264_err_t he = esp_h264_dec_process(hdec, &in, &out);
                    t_h264 += esp_timer_get_time() - t_h0;
                    if (he != ESP_H264_ERR_OK) {
                        ESP_LOGW(TAG, "H.264 解码失败: %d", (int)he);
                        break;
                    }
                    if (out.out_size > 0) {
                        if (s_seek_ms > 0 && fr.pts < s_seek_ms) {
                            /* 跳到目标的关键帧到目标之间：只解码，不转换/显示 */
                            last_vpts = s_seek_ms;
                        } else {
                        if (!seek_go_done) {
                            seek_go_done = true;
                            s_audio_go = true;
                            int64_t w0 = esp_timer_get_time();
                            while (s_audio_ready == false && !s_stop &&
                                   (esp_timer_get_time() - w0) < 2000000) {
                                vTaskDelay(pdMS_TO_TICKS(2));
                            }
                            // Wait for the first real PCM consumption, not only AAC init.
                            while (!s_stop && !s_paused && s_mp4_audio_task && music_bt_connected() &&
                                   !music_player_position_ms() && esp_timer_get_time() - w0 < 2200000) {
                                vTaskDelay(pdMS_TO_TICKS(5));
                            }
                            ESP_LOGI(TAG, "MP4 音画起播同步: 等待音频就绪 %lld ms (%s)",
                                     (long long)((esp_timer_get_time() - w0) / 1000),
                                     s_seek_ms ? "seek" : "start");
                            start_us = esp_timer_get_time() - (int64_t)fr.pts * 1000;
                            pause_shift = 0;
                            s_pos_ms = s_seek_ms;
                            /* 从真正起播开始统计性能，seek 跳过区的解码耗时不计入 */
                            t_read = t_h264 = t_conv = 0;
                            dbg_in = dbg_conv = dbg_ppa = dbg_drop = 0;
                            dbg_last_wall = esp_timer_get_time();
                        }
                        last_vpts = fr.pts;
                        int64_t due = start_us + pause_shift + (int64_t)fr.pts * 1000;
                        int64_t now = esp_timer_get_time();
                        // Follow the BT source sample clock, not elapsed wall time
                        // during startup, stalls or suspend/resume. Fall back if silent.
                        uint32_t played = music_player_position_ms();
                        av_delta_ms = (int64_t)s_seek_ms + played - last_vpts;
                        if (played != prev_audio_ms) {
                            prev_audio_ms = played;
                            last_audio_tick = now;
                        }
                        if (played && music_bt_connected() && now - last_audio_tick < 400000 &&
                            av_delta_ms > -400 && av_delta_ms < 1000) {
                            due = now - av_delta_ms * 1000;
                            start_us = due - pause_shift - (int64_t)last_vpts * 1000;
                        }
                        if (now - due > 120000 || av_delta_ms > 120) last_lag_us = now;
                        atomic_store(&s_mp4_behind, s_isolate_decoder && last_lag_us &&
                                     now - last_lag_us < 3000000);
                        int64_t frame_us = (mi.fps > 0) ? (int64_t)(1000000u / mi.fps) : 50000;
                        /* 只有读取+H.264 本身还赶得上帧间隔时，丢转换才有意义；
                           如果解码本身已经慢于实时，丢显示只会让画面冻结，需靠降低源帧率/分辨率解决。 */
                        int64_t decode_us = frame_read_us + (t_h264 - h264_frame_start);
                        bool drop = !dropped_previous && (decode_us < frame_us) &&
                                    ((now - due) > frame_us + frame_us / 2);
                        dropped_previous = drop;

                        /* 解码器输出按 16 宏块对齐（可能比可见尺寸大），用它的实际宽高作为步幅，
                           只采样可见区域 mi.width × mi.height，避免底部/右侧被拉伸 */
                        if (!drop) {
                            uint32_t decw = mi.width, dech = mi.height;
                            if (hparam) {
                                esp_h264_resolution_t res = {0};
                                if (esp_h264_dec_get_resolution(hparam, &res) == ESP_H264_ERR_OK &&
                                    res.width > 0 && res.height > 0) {
                                    decw = res.width;
                                    dech = res.height;
                                }
                            }
                            int fb = pick_free_buffer();
                            if (fb >= 0) {
                                calc_fit(mi.width, mi.height, &dw, &dh);
                                int64_t t_c0 = esp_timer_get_time();
                                bool converted = false;
                                /* PPA 使用固定 1:1 尺寸；其它比例/拉伸模式继续 CPU 缩放 */
                                if (ppa_ready && dw == mi.width && dh == mi.height &&
                                    ((decw | dech) & 1u) == 0 &&
                                    (((uintptr_t)s_fb[fb]) & (VIDEO_PPA_ALIGN - 1u)) == 0) {
                                    uint32_t out_sz = ppa_align_up(dw * dh * 2u);
                                    if (out_sz <= s_fb_alloc_bytes &&
                                        ppa_pack_i420(out.outbuf, decw, dech,
                                                      mi.width, mi.height, ppa_packed)) {
                                        ppa_cfg.out.buffer = s_fb[fb];
                                        ppa_cfg.out.buffer_size = out_sz;
                                        esp_err_t pe = ppa_do_scale_rotate_mirror(ppa_client, &ppa_cfg);
                                        if (pe == ESP_OK) {
                                            rgb565_fix_endian(s_fb[fb], (size_t)dw * dh);
                                            converted = true;
                                            dbg_ppa++;
                                        } else {
                                            ESP_LOGW(TAG, "PPA 转换失败(%s)，本帧及后续回退 CPU",
                                                     esp_err_to_name(pe));
                                            ppa_ready = false;
                                        }
                                    }
                                }
                                if (!converted) {
                                    mp4_i420_to_rgb565(out.outbuf, decw, dech, mi.width, mi.height, s_fb[fb], dw, dh);
                                }
                                t_conv += esp_timer_get_time() - t_c0;
                                dbg_conv++;
                                while (!s_stop) {
                                    now = esp_timer_get_time();
                                    if (now >= due) {
                                        break;
                                    }
                                    vTaskDelay(pdMS_TO_TICKS(5));
                                }
                                if (!s_stop) {
                                    publish_frame(fb, dw, dh);
                                    dbg_vf++;
                                }
                            } else {
                                drop = true;
                            }
                        }
                        if (drop) {
                            dbg_drop++;
                            dbg_drop_total++;
                        }
                    }
                    }
                    if (in.consume == 0) {
                        break;
                    }
                    in.raw_data.buffer += in.consume;
                    in.raw_data.len -= in.consume;
                }
            }
            s_pos_ms = last_vpts;
            if (seek_go_done && dbg_in >= 60) {
                int64_t now2 = esp_timer_get_time();
                int64_t late_ms = (now2 - (start_us + pause_shift + (int64_t)last_vpts * 1000)) / 1000;
                int64_t perf_us = (now2 - dbg_last_wall) / dbg_in;
                float temp_c = chip_temp_c();
                ESP_LOGI(TAG, "MP4 性能: 显示=%lu 丢帧=%lu/%lu 输入=%lu vpts=%lums audio=%lums av=%lldms late=%lldms 平均=%lldus 读取=%lldus H264=%lldus 转换=%lldus 音频缓冲=%lu PPA=%lu/%lu 温度=%.1f 核心=%d",
                         (unsigned long)dbg_vf, (unsigned long)dbg_drop,
                         (unsigned long)dbg_drop_total, (unsigned long)dbg_in,
                         (unsigned long)last_vpts,
                         (unsigned long)music_player_position_ms(),
                         (long long)av_delta_ms, (long long)late_ms, (long long)perf_us,
                         (long long)(t_read / dbg_in), (long long)(t_h264 / dbg_in),
                         (long long)(dbg_conv ? (t_conv / dbg_conv) : 0),
                         (unsigned long)music_player_buffer_bytes(),
                         (unsigned long)dbg_ppa, (unsigned long)dbg_conv,
                         temp_c, (int)xPortGetCoreID());
                dbg_last_wall = now2;
                t_read = t_h264 = t_conv = 0;
                dbg_in = dbg_conv = dbg_ppa = dbg_drop = 0;
            }
        } else {
            /* 其他流忽略 */
        }
        esp_extractor_release_frame(ext, &fr);
    }

done_clean:
    s_mp4_audio_stop = true;
    for (int wi = 0; wi < 500 && s_mp4_audio_task; wi++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (ppa_client) {
        ppa_unregister_client(ppa_client);
        ppa_client = NULL;
    }
    if (ppa_packed) {
        heap_caps_free(ppa_packed);
        ppa_packed = NULL;
    }
    if (hdec) {
        esp_h264_dec_close(hdec);
        esp_h264_dec_del(hdec);
    }
    if (ext) {
        esp_extractor_close(ext);
    }
    free(cfg);
    if (io) {
        free(io->cache);
        free(io);
    }
    free(spspps);
    free(hbuf);
    music_player_end_stream();
    s_finished = true;
done_fp:
    fclose(fp);
done:
    esp_log_level_set("BT_L2CAP", old_l2cap_level);
    s_running = false;
    vTaskDelete(NULL);
}


/* ---------- AVI 顺序读缓存（64KB，避开 stdio 小读延迟） ---------- */
typedef struct {
    FIL *fp;
    uint8_t *buf;
    avi_prefetch_t *prefetch;
    const uint8_t *block;
    uint32_t buf_pos;
    uint32_t buf_len;
    uint32_t pos;       /* 当前逻辑位置 */
    uint32_t nfill;
    uint32_t fillbytes;
} avi_io_t;

static bool aio_fill(avi_io_t *io)
{
    io->block = io->buf;
    size_t got = io->prefetch ? avi_prefetch_next(io->prefetch, &io->block)
                              : avi_read(io->fp, io->buf, 64 * 1024);
    if (got == 0) {
        io->buf_len = 0;
        return false;
    }
    io->buf_pos = io->pos;
    io->buf_len = (uint32_t)got;
    io->nfill++;
    io->fillbytes += (uint32_t)got;
    return true;
}

static bool aio_read(avi_io_t *io, void *dst, uint32_t n)
{
    uint8_t *out = (uint8_t *)dst;
    if (!io->buf && !io->prefetch) {
        size_t got = avi_read(io->fp, out, n);
        io->pos += (uint32_t)got;
        return got == n;
    }
    while (n > 0) {
        uint32_t off = io->pos - io->buf_pos;
        if (io->buf_len == 0 || off >= io->buf_len) {
            if (!aio_fill(io)) {
                return false;
            }
            off = 0;
        }
        uint32_t avail = io->buf_len - off;
        uint32_t take = (n < avail) ? n : avail;
        if (out) { memcpy(out, io->block + off, take); out += take; }
        io->pos += take;
        n -= take;
    }
    return true;
}

static bool aio_skip(avi_io_t *io, uint32_t n)
{
    // Large ix## and idx1 chunks can take over a second to stream from SD.
    // Stop the producer before changing the physical FatFs cursor.
    if (n > 128u * 1024u) {
        uint64_t target = (uint64_t)io->pos + n;
        if (target > f_size(io->fp) || s_stop) return false;
        bool restart = io->prefetch != NULL;
        avi_prefetch_close(io->prefetch);
        io->prefetch = NULL;
        io->block = NULL;
        io->buf_len = 0;
        if (s_stop || avi_seek_abs(io->fp, target)) return false;
        io->pos = (uint32_t)target;
        if (restart) io->prefetch = avi_prefetch_start(io->fp, &s_stop);
        return true;
    }
    if (io->prefetch || io->buf) return aio_read(io, NULL, n);
    uint8_t tmp[256];
    while (n > 0) {
        uint32_t take = (n > sizeof(tmp)) ? (uint32_t)sizeof(tmp) : n;
        if (!aio_read(io, tmp, take)) {
            return false;
        }
        n -= take;
    }
    return true;
}

/* OpenDML：顺序扫描到下一个 LIST movi。成功后 io->pos 在 movi 数据开头。 */
static bool avi_find_next_movi(avi_io_t *io, uint32_t pos, uint32_t *out_start, uint32_t *out_end)
{
    uint8_t h[12];
    for (;;) {
        if (!aio_read(io, h, 8)) {
            return false;
        }
        pos += 8;
        uint32_t sz = le32(h + 4);
        if (!memcmp(h, "RIFF", 4)) {
            if (!aio_read(io, h, 4)) {
                return false;
            }
            pos += 4;
            ESP_LOGI(TAG, "OpenDML 段: %.4s", h);
            continue;
        }
        if (!memcmp(h, "LIST", 4)) {
            if (sz < 4) {
                return false;
            }
            if (!aio_read(io, h, 4)) {
                return false;
            }
            pos += 4;
            uint32_t body = sz - 4;
            if (!memcmp(h, "movi", 4)) {
                *out_start = pos;
                if ((uint64_t)pos + body > f_size(io->fp)) return false;
                *out_end = pos + body;
                return true;
            }
            if (!aio_skip(io, body + (sz & 1))) {
                return false;
            }
            pos += body + (sz & 1);
            continue;
        }
        if (sz == UINT32_MAX) return false;
        uint32_t skip = sz + (sz & 1);
        if (!aio_skip(io, skip)) {
            return false;
        }
        pos += skip;
    }
}

// Immutable until the worker exits, even if the media list is rescanned.
static uint32_t s_part_start[VIDEO_MAX_FILES + 1];
static unsigned s_part_count;

// The AVI main header truncates 30 fps to 33333 us. Use the stream
// timebase for part boundaries so a 30-frame clip lasts exactly 1 s.
static uint64_t avi_duration_us(const avi_t *avi)
{
    if (avi->video_rate && avi->video_scale) {
        uint64_t ticks = (uint64_t)avi->total_frames * avi->video_scale;
        if (ticks <= UINT64_MAX / 1000000) return ticks * 1000000 / avi->video_rate;
    }
    return (uint64_t)avi->total_frames * (avi->frame_us ? avi->frame_us : 33333);
}

static unsigned avi_part_at(uint32_t ms)
{
    unsigned i = 0;
    while (i + 1 < s_part_count && ms >= s_part_start[i+1]) ++i;
    return i;
}

static uint32_t avi_local_audio_ms(uint32_t base)
{
    uint32_t played = music_player_position_ms();
    return played > base ? played - base : 0;
}

static bool play_avi_part(const char *path, uint32_t base_ms, uint32_t seek_ms, uint32_t audio_base)
{
    bool complete = false;
    FIL *fp = avi_open(path);
    if (!fp) {
        snprintf(s_err, sizeof(s_err), "无法打开文件");
        goto done;
    }
    /* Index lookup and streaming use the same scratch space, never the task stack. */
    uint8_t *iobuf = ps_malloc(64 * 1024);
    avi_t avi;
    if (!avi_parse(fp, &avi, !seek_ms) || avi.video_stream < 0) {
        snprintf(s_err, sizeof(s_err), "不是有效的 MJPEG AVI 文件");
        goto done_fp;
    }
    char h4[5] = { (char)(avi.video_handler & 0xFF), (char)((avi.video_handler >> 8) & 0xFF),
                   (char)((avi.video_handler >> 16) & 0xFF), (char)((avi.video_handler >> 24) & 0xFF), 0 };
    if (strcasecmp(h4, "MJPG") != 0 && strncasecmp(h4, "dmb1", 4) != 0) {
        snprintf(s_err, sizeof(s_err), "仅支持 MJPEG 视频（当前 %s）", h4);
        goto done_fp;
    }
    uint32_t max_w = s_max_height * 16 / 9;
    if (avi.width > max_w || avi.height > s_max_height) {
        snprintf(s_err, sizeof(s_err), "分辨率 %lux%lu 超过限制 %luP",
                 (unsigned long)avi.width, (unsigned long)avi.height,
                 (unsigned long)s_max_height);
        goto done_fp;
    }

    /* 目标显示尺寸：每帧按当前画面模式计算（支持播放中切换） */
    uint32_t dw = 0, dh = 0;
    calc_fit(avi.width, avi.height, &dw, &dh);

    uint32_t frame_us = avi.frame_us ? avi.frame_us : 33333;
    uint32_t duration_ms = (uint32_t)(avi_duration_us(&avi) / 1000);
    ESP_LOGI(TAG, "AVI bytes=%lu frames=%lu duration=%lums first_end=%lu indx=%lu",
             (unsigned long)f_size(fp), (unsigned long)avi.total_frames, (unsigned long)duration_ms,
             (unsigned long)avi.movi_end, (unsigned long)avi.super_size);
    uint32_t seek_frame = 0;
    uint32_t seek_file_pos = 0;
    bool do_seek = false;
    if (seek_ms > 0) {
        uint32_t target_ms = seek_ms;
        if (duration_ms > 0 && target_ms >= duration_ms) {
            target_ms = duration_ms - 1;
        }
        seek_frame = (uint32_t)((uint64_t)target_ms * 1000 / frame_us);
        if (seek_frame >= avi.total_frames) {
            seek_frame = avi.total_frames ? avi.total_frames - 1 : 0;
        }
        if (avi_odml_seek(fp, &avi, seek_frame, &seek_file_pos) ||
            avi_idx1_seek(fp, &avi, seek_frame, &seek_file_pos, iobuf)) {
            do_seek = true;
            ESP_LOGI(TAG, "AVI seek: %lu ms -> frame %lu @ file %lu",
                     (unsigned long)target_ms, (unsigned long)seek_frame, (unsigned long)seek_file_pos);
        } else {
            ESP_LOGW(TAG, "AVI index miss, scanning up to 16 MiB for frame %u", (unsigned)seek_frame);
        }
    }
    ESP_LOGI(TAG, "开始播放 %s: %lux%lu @%luus, 音频 %s (%luHz %uch %ubit)",
             path, (unsigned long)avi.width, (unsigned long)avi.height,
             (unsigned long)frame_us,
             avi.has_audio ? (avi.audio_format == 1 ? "PCM" : "MP3") : "无",
             (unsigned long)avi.audio_rate, avi.audio_channels, avi.audio_bits);

    vdec_t dec;
    if (!vdec_init(&dec)) {
        snprintf(s_err, sizeof(s_err), "JPEG 解码器初始化失败");
        goto done_fp;
    }
    adec_t adec;
    adec_init(&adec, avi.has_audio ? avi.audio_format : 0);



    uint8_t *chunk = NULL;
    size_t chunk_cap = 0;
    uint32_t frame_idx = do_seek ? seek_frame : 0;
    int64_t start_us = esp_timer_get_time() - (int64_t)frame_idx * frame_us;
    int64_t pause_shift = 0;
    int64_t t_vdec = 0, t_scale = 0, t_read = 0, t_afeed = 0, t_await = 0;
    int64_t dbg_bytes = 0;
    uint32_t dbg_nfill = 0, dbg_fillb = 0;
    int64_t dbg_last_wall = esp_timer_get_time();
    avi_io_t ioi = {0};
    uint32_t pos = do_seek ? seek_file_pos : avi.movi_start;
    s_pos_ms = base_ms + (uint32_t)((uint64_t)frame_idx * frame_us / 1000);

    if (avi_seek_abs(fp, pos) != 0) {
        snprintf(s_err, sizeof(s_err), "定位视频数据失败");
        goto done_stream;
    }
    ioi.prefetch = avi_prefetch_start(fp, &s_stop);
    if (ioi.prefetch) { free(iobuf); iobuf = NULL; }
    ESP_LOGI(TAG, "MJPEG prefetch=%d PPA=%d", !!ioi.prefetch, !!dec.ppa);
    ioi.fp = fp;
    ioi.buf = iobuf;
    ioi.pos = pos;

    bool started = false, primed = false;
    uint32_t played_prev = 0, produced = 0, dropped = 0;
    int64_t drift = 0;
    bool skipped_last = false, segment_changed = false;
    while (!s_stop) {
        if ((uint64_t)pos + 8 > avi.movi_end) {
            uint32_t padding = avi.movi_end - pos + (avi.movi_end & 1u);
            if (pos > avi.movi_end || (padding && !aio_skip(&ioi, padding))) break;
            pos += padding;
            uint32_t ns = 0, ne = 0;
            if (!avi_find_next_movi(&ioi, pos, &ns, &ne) || ne <= ns) {
                complete = !f_error(fp) && (s_part_count == 1 || frame_idx >= avi.total_frames);
                ESP_LOGI(TAG, "AVI seg: no next movi at pos=%lu (playback end)", (unsigned long)pos);
                break;
            }
            segment_changed = true;
            avi.movi_start = ns;
            avi.movi_end = ne;
            pos = ns;
            ESP_LOGI(TAG, "继续下一 AVI 段: pos=%lu end=%lu",
                     (unsigned long)ns, (unsigned long)ne);
            continue;
        }
        if (s_paused) {
            int64_t p0 = esp_timer_get_time();
            while (s_paused && !s_stop) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            pause_shift += esp_timer_get_time() - p0;
            continue;
        }
        int64_t rd0 = esp_timer_get_time();
        uint8_t hdr[8];
        if (!aio_read(&ioi, hdr, 8)) {
            break;
        }
        uint32_t sz = le32(hdr + 4);
        pos += 8;
        if (sz == 0xFFFFFFFFu) {
            break;
        }
        if (!memcmp(hdr, "LIST", 4)) {
            if (sz < 4) {
                break;
            }
            char type[4];
            if (!aio_read(&ioi, type, 4)) {
                break;
            }
            pos += 4;
            sz -= 4;
            if (!memcmp(type, "rec ", 4)) {
                continue;
            }
            if (!aio_skip(&ioi, sz + (sz & 1))) {
                break;
            }
            pos += sz + (sz & 1);
            continue;
        }
        int sid = -1;
        if (hdr[0] >= '0' && hdr[0] <= '9' && hdr[1] >= '0' && hdr[1] <= '9') {
            sid = (hdr[0] - '0') * 10 + (hdr[1] - '0');
        }
        bool is_video = (sid == avi.video_stream && hdr[2] == 'd');
        bool is_audio = (sid == avi.audio_stream && hdr[2] == 'w');
        if (!is_video && !is_audio) {
            if (!aio_skip(&ioi, sz + (sz & 1))) {
                break;
            }
            pos += sz + (sz & 1);
            continue;
        }
        if ((uint64_t)pos + sz + (sz & 1) > avi.movi_end) {
            snprintf(s_err, sizeof(s_err), "AVI 数据块越界");
            break;
        }
        if (!do_seek && seek_frame) {
            if (pos > 16u * 1024 * 1024) {
                snprintf(s_err, sizeof(s_err), "该位置没有可用的 AVI 索引");
                break;
            }
            if (!is_video || frame_idx < seek_frame) {
                if (!aio_skip(&ioi, sz + (sz & 1))) break;
                pos += sz + (sz & 1);
                if (is_video) frame_idx++;
                continue;
            }
            do_seek = true;
            start_us = esp_timer_get_time() - pause_shift - (int64_t)frame_idx * frame_us;
            ESP_LOGI(TAG, "AVI scan seek: frame %u", (unsigned)frame_idx);
        }
        if (is_video) {
            if (segment_changed && started) {
                // Only charge elapsed time to the timeline if PCM also advanced.
                int64_t pts = (int64_t)frame_idx * frame_us;
                uint32_t pcm = avi_local_audio_ms(audio_base);
                int64_t audio_pts = (int64_t)seek_frame * frame_us + (int64_t)pcm * 1000;
                if (avi.has_audio && music_bt_connected() && pcm &&
                    audio_pts > pts - 250000 && audio_pts < pts + 250000) pts = audio_pts;
                int64_t now = esp_timer_get_time();
                int64_t gap = now - pause_shift - start_us - pts;
                if (gap > (int64_t)frame_us) start_us += gap;
                ESP_LOGI(TAG, "AVI segment gap=%lldms frame=%u", (long long)(gap/1000), (unsigned)frame_idx);
                segment_changed = false;
                skipped_last = false;
            }
            const int64_t due = start_us + pause_shift + (int64_t)frame_idx * frame_us;
            // MJPEG frames are independent. Never skip two consecutive images.
            skipped_last = started && !skipped_last && frame_idx > seek_frame &&
                           esp_timer_get_time() - due > 2LL * frame_us;
            if (skipped_last || !sz) {
                dropped++;
                if (!aio_skip(&ioi, sz + (sz & 1))) break;
                pos += sz + (sz & 1);
                ++frame_idx;
                s_pos_ms = base_ms + (uint64_t)frame_idx * frame_us / 1000;
                continue;
            }
        }
        if (is_video) {
            if (!vdec_reserve(&dec, sz)) { snprintf(s_err, sizeof(s_err), "MJPEG input too large"); break; }
        } else if (sz > chunk_cap) {
            uint8_t *nb = ps_malloc(sz);
            if (!nb) {
                break;
            }
            if (chunk) {
                free(chunk);
            }
            chunk = nb;
            chunk_cap = sz;
        }
        if (!aio_read(&ioi, is_video ? dec.in_buf : chunk, sz)) {
            break;
        }
        pos += sz;
        if (sz & 1) {
            uint8_t padb;
            if (!aio_read(&ioi, &padb, 1)) {
                break;
            }
            pos += 1;
        }

        t_read += esp_timer_get_time() - rd0;
        dbg_bytes += 8 + sz;
        if (is_audio) {
            int64_t af0 = esp_timer_get_time();
            video_audio_feed(&adec, chunk, sz, &avi);
            t_afeed += esp_timer_get_time() - af0;
            /* 限制音频预缓冲，避免音画不同步 */
            int64_t aw0 = esp_timer_get_time();
            // A2DP may take a second to leave sniff mode. Keep the first picture
            // on screen until PCM starts moving instead of accruing late frames.
            if (!primed && music_bt_connected() && music_player_buffer_bytes() >= 4096) {
                primed = true;
                while (!s_stop && !s_paused && music_bt_connected() &&
                       !avi_local_audio_ms(audio_base) && esp_timer_get_time()-aw0 < 1800000) {
                    vTaskDelay(pdMS_TO_TICKS(5));
                }
                uint32_t played = avi_local_audio_ms(audio_base);
                if (started) {
                    int64_t now = esp_timer_get_time();
                    start_us = now - pause_shift - (int64_t)seek_frame * frame_us - (int64_t)played * 1000;
                    dbg_last_wall = now;
                }
                ESP_LOGI(TAG, "AVI prime=%lldms pcm=%ums", (long long)((esp_timer_get_time()-aw0)/1000),
                         (unsigned)played);
            }
            while (!s_stop && music_bt_connected() &&
                   music_player_buffer_bytes() > 110000) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            t_await += esp_timer_get_time() - aw0;
        } else {
            uint32_t fw = 0, fh = 0;
            int64_t tv0 = esp_timer_get_time();
            bool vok = vdec_frame(&dec, dec.in_buf, sz, &fw, &fh);
            t_vdec += esp_timer_get_time() - tv0;
            if (vok) {
                int fb = pick_free_buffer();
                if (fb >= 0) {
                    calc_fit(fw, fh, &dw, &dh);
                    int64_t ts0 = esp_timer_get_time();
                    scale_rgb565(&dec, fw, fh, s_fb[fb], dw, dh);
                    t_scale += esp_timer_get_time() - ts0;
                    int64_t now_us = esp_timer_get_time();
                    int64_t pts = (int64_t)frame_idx * frame_us;
                    if (!started) {
                        started = true;
                        start_us = now_us - pause_shift - pts;
                        dbg_last_wall = now_us;
                    }
                    // Only discipline the wall clock while A2DP is consuming PCM.
                    uint32_t played = avi_local_audio_ms(audio_base);
                    if (avi.has_audio && music_bt_connected() && played > played_prev) {
                        drift = now_us - start_us - pause_shift -
                                ((int64_t)seek_frame * frame_us + (int64_t)played * 1000);
                        if (drift > 15000 || drift < -15000) {
                            start_us += drift > 0 ? 1500 : -1500;
                        }
                    }
                    played_prev = played;
                    int64_t due = start_us + pause_shift + (int64_t)frame_idx * frame_us;
                    while (!s_stop) {
                        int64_t now = esp_timer_get_time();
                        if (now >= due) {
                            break;
                        }
                        vTaskDelay(pdMS_TO_TICKS(5));
                    }
                    if (!s_stop) {
                        publish_frame(fb, dw, dh);
                        frame_idx++;
                        s_pos_ms = base_ms + (uint32_t)((uint64_t)frame_idx * frame_us / 1000);
                        if (++produced == 100) {
                            int64_t now = esp_timer_get_time();
                            ESP_LOGI(TAG, "MJPEG 100 frames %lldms drop=%u drift=%lldms bt=%d abuf=%u "
                                          "us/frame jpeg=%lld scale=%lld read=%lld audio=%lld wait=%lld bytes=%lld fills=%u/%u",
                                     (long long)((now-dbg_last_wall)/1000), (unsigned)dropped,
                                     (long long)(drift/1000), music_bt_connected(), (unsigned)music_player_buffer_bytes(),
                                     (long long)(t_vdec/100), (long long)(t_scale/100),
                                     (long long)(t_read/100), (long long)(t_afeed/100),
                                     (long long)(t_await/100), (long long)(dbg_bytes/100),
                                     (unsigned)(ioi.nfill-dbg_nfill), (unsigned)(ioi.fillbytes-dbg_fillb));
                            produced = dropped = 0;
                            dbg_last_wall = now;
                            t_vdec = t_scale = t_read = t_afeed = t_await = 0;
                            dbg_bytes = 0;
                            dbg_nfill = ioi.nfill;
                            dbg_fillb = ioi.fillbytes;
                        }
                    }
                }
            } else {
                ESP_LOGW(TAG, "帧 %lu 解码失败", (unsigned long)frame_idx);
                ++frame_idx;
            }
        }
    }

done_stream:
    avi_prefetch_close(ioi.prefetch);
    free(chunk);
    vdec_deinit(&dec);
    adec_deinit(&adec);

done_fp:
    f_close(fp);
    free(fp);
    if (iobuf) {
        free(iobuf);
    }
done:
    if (!complete && !s_stop && !s_err[0]) snprintf(s_err, sizeof(s_err), "AVI 读取中断");
    return complete && !s_stop && !s_err[0];
}

static void video_worker(void *arg)
{
    (void)arg;
    char path[VIDEO_PATH_MAX];
    unsigned first = avi_part_at(s_seek_ms);
    if (!s_stop) music_player_begin_stream();
    if (s_paused) music_player_set_pause(true);
    for (unsigned i = first; i < s_part_count && !s_stop; ++i) {
        if (i && !avi_part_path(s_play_path, i+1, path)) {
            snprintf(s_err, sizeof(s_err), "AVI 分段路径错误");
            break;
        }
        uint32_t local = i == first ? s_seek_ms - s_part_start[i] : 0;
        // Keep queued PCM across file boundaries. The A2DP ring is 44.1 kHz stereo S16.
        uint32_t audio_base = music_player_position_ms() +
            (uint32_t)((uint64_t)music_player_buffer_bytes() * 1000 / (44100 * 4));
        ESP_LOGI(TAG, "AVI part=%u/%u base=%u local=%u total=%u", i+1, s_part_count,
                 (unsigned)s_part_start[i], (unsigned)local, (unsigned)s_dur_ms);
        if (!play_avi_part(i ? path : s_play_path, s_part_start[i], local, audio_base)) break;
        if (s_part_count > 1) s_pos_ms = s_part_start[i+1];
    }
    music_player_end_stream();
    s_finished = true;
    s_running = false;
    vTaskDelete(NULL);
}

static esp_err_t video_player_start(const char *path, uint32_t max_height, video_info_t *info, uint32_t seek_ms)
{
    if (!path || !s_files) {
        return ESP_ERR_INVALID_ARG;
    }
    video_player_stop();
    for (int i = 0; i < 300 && s_running; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_running) {
        snprintf(s_err, sizeof(s_err), "上一段播放尚未停止，请稍后重试");
        return ESP_ERR_TIMEOUT;
    }
    s_err[0] = 0;
    s_max_height = max_height;
    s_seek_ms = seek_ms;
    s_pos_ms = seek_ms;
    atomic_store(&s_mp4_behind, false);
    s_cur_mp4 = false;

    if (!video_ensure_frame_buffers()) {
        snprintf(s_err, sizeof(s_err), "内存不足，无法分配视频帧缓冲");
        return ESP_ERR_NO_MEM;
    }

    /* MP4 走 extractor + H.264 软解路径 */
    size_t plen = strlen(path);
    if (plen > 4 && (strcasecmp(path + plen - 4, ".mp4") == 0 ||
                     strcasecmp(path + plen - 4, ".m4v") == 0)) {
        s_cur_mp4 = true;
        video_info_t mi2;
        if (!mp4_probe(path, max_height, &mi2, s_err, sizeof(s_err))) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        s_dur_ms = mi2.duration_ms;
        if (info) {
            *info = mi2;
        }
        snprintf(s_play_path, sizeof(s_play_path), "%s", path);
        s_stop = false;
        s_paused = false;
        s_ready_idx = -1;
        s_seq++;
        s_finished = false;
        s_running = true;
        s_isolate_decoder = settings_wifi_ready();
        if (xTaskCreatePinnedToCore(mp4_worker, "video_mp4", 8192, NULL, 6, NULL, s_isolate_decoder ? 1 : 0) != pdPASS) {
            s_running = false;
            snprintf(s_err, sizeof(s_err), "视频任务创建失败");
            return ESP_ERR_NO_MEM;
        }
        return ESP_OK;
    }

    /* 先探测文件信息并校验 */
    FIL *fp = avi_open(path);
    if (!fp) {
        snprintf(s_err, sizeof(s_err), "无法打开文件");
        return ESP_ERR_NOT_FOUND;
    }
    avi_t avi;
    bool ok = avi_parse(fp, &avi, true) && avi.video_stream >= 0;
    f_close(fp);
    free(fp);
    if (!ok) {
        snprintf(s_err, sizeof(s_err), "不是有效的 MJPEG AVI 文件");
        return ESP_ERR_INVALID_ARG;
    }
    s_part_count = 1;
    for (int i = 0; i < s_file_count; ++i) {
        if (!strcmp(path, s_files[i].path) && s_files[i].parts > 1) {
            s_part_count = s_files[i].parts;
            break;
        }
    }
    s_part_start[0] = 0;
    uint64_t total_us = 0;
    for (unsigned i = 0; i < s_part_count; ++i) {
        avi_t part = avi;
        if (i) {
            char next[VIDEO_PATH_MAX];
            FIL *other = avi_part_path(path, i+1, next) ? avi_open(next) : NULL;
            bool valid = other && avi_parse(other, &part, true) && part.video_stream >= 0;
            if (other) { f_close(other); free(other); }
            if (!valid || part.video_handler != avi.video_handler || part.width != avi.width ||
                part.height != avi.height || part.frame_us != avi.frame_us) {
                snprintf(s_err, sizeof(s_err), "无法读取或格式不匹配 part%03u", i+1);
                return ESP_ERR_INVALID_ARG;
            }
        }
        total_us += avi_duration_us(&part);
        if ((s_part_count > 1 && !part.total_frames) || total_us / 1000 > UINT32_MAX) {
            snprintf(s_err, sizeof(s_err), "AVI 时长无效 part%03u", i+1);
            return ESP_ERR_INVALID_ARG;
        }
        s_part_start[i+1] = (uint32_t)(total_us / 1000);
    }
    s_dur_ms = s_part_start[s_part_count];
    char h4[5] = { (char)(avi.video_handler & 0xFF), (char)((avi.video_handler >> 8) & 0xFF),
                   (char)((avi.video_handler >> 16) & 0xFF), (char)((avi.video_handler >> 24) & 0xFF), 0 };
    if (strcasecmp(h4, "MJPG") != 0 && strncasecmp(h4, "dmb1", 4) != 0) {
        snprintf(s_err, sizeof(s_err), "仅支持 MJPEG 视频（当前 %s）", h4);
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t max_w = max_height * 16 / 9;
    if (avi.width > max_w || avi.height > max_height) {
        snprintf(s_err, sizeof(s_err), "分辨率 %lux%lu 超过限制 %luP，请切换分辨率上限",
                 (unsigned long)avi.width, (unsigned long)avi.height,
                 (unsigned long)max_height);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (info) {
        memset(info, 0, sizeof(*info));
        info->width = avi.width;
        info->height = avi.height;
        info->fps_x100 = avi.frame_us ? (uint32_t)(100000000ULL / avi.frame_us) : 0;
        info->duration_ms = s_dur_ms;
        info->audio_rate = avi.audio_rate;
        info->audio_channels = avi.audio_channels;
        info->audio_bits = avi.audio_bits;
        info->audio_format = avi.audio_format;
        info->has_audio = avi.has_audio;
    }

    s_play_path[VIDEO_PATH_MAX - 1] = 0;
    snprintf(s_play_path, sizeof(s_play_path), "%s", path);
    s_stop = false;
    s_paused = false;
    s_ready_idx = -1;
    s_seq++;
    s_finished = false;
    s_running = true;
    if (xTaskCreate(video_worker, "video", 8192, NULL, 6, NULL) != pdPASS) {
        s_running = false;
        snprintf(s_err, sizeof(s_err), "视频任务创建失败");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t video_player_play(const char *path, uint32_t max_height, video_info_t *info)
{
    return video_player_start(path, max_height, info, 0);
}

esp_err_t video_player_seek(uint32_t ms)
{
    if (!s_play_path[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t dur = s_dur_ms;
    if (dur > 0 && ms >= dur) {
        ms = dur - 1;
    }
    bool paused = s_paused;
    char path[VIDEO_PATH_MAX];
    snprintf(path, sizeof(path), "%s", s_play_path);
    uint32_t mh = s_max_height;
    ESP_LOGI(TAG, "seek 请求: %lu ms (%s)", (unsigned long)ms, path);
    esp_err_t e = video_player_start(path, mh, NULL, ms);
    if (e == ESP_OK && paused) {
        video_player_set_pause(true);
    }
    return e;
}

void video_player_stop(void)
{
    s_stop = true;
    s_paused = false;
    music_player_stop();
}

void video_player_release_frame_buffers(void)
{
    if (!s_fb_mtx) {
        return;
    }
    s_stop = true;
    s_paused = false;
    for (int i = 0; i < 300 && s_running; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_running) {
        ESP_LOGW(TAG, "解码任务未停止，暂保留视频帧缓冲");
        return;
    }
    xSemaphoreTake(s_fb_mtx, portMAX_DELAY);
    for (int i = 0; i < 3; i++) {
        if (s_fb[i]) {
            heap_caps_free(s_fb[i]);
            s_fb[i] = NULL;
        }
        s_fb_cap[i] = 0;
        s_fb_w[i] = 0;
        s_fb_h[i] = 0;
    }
    s_show_idx = -1;
    s_ready_idx = -1;
    xSemaphoreGive(s_fb_mtx);
    ESP_LOGI(TAG, "视频帧缓冲已释放");
}
