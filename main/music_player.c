/*
 * TF 卡音乐播放模块（流式解码 → PCM 环形缓冲 → 蓝牙 A2DP）
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "app_resource.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"

#include "music_player.h"
#include "perf_monitor.h"
#include "media_index.h"

static const char *TAG = "music";

#define MOUNT_POINT  "/sdcard"

#define RB_SIZE      (256 * 1024)     /* PSRAM，约 1.48s 抗抖动（实验值；回退改回 128KB） */
#define FILE_CHUNK   (64 * 1024)      /* SD 读取块（实验值；回退改回 32KB） */
#define PCM_OUT_MAX  (8 * 1024)
#define OUT_RATE     44100
#define PCM_CONVERT_FRAMES 2048
#define PCM_DECODE_LIMIT (512 * 1024)

/* ---------------- 工具 ---------------- */
static void *ps_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!p) {
        p = malloc(n);
    }
    return p;
}

static void safe_copy(char *dst, size_t dst_len, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_len) {
        n = dst_len - 1;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ---------------- 状态 ---------------- */
static uint8_t *s_rb = NULL;
static size_t s_rb_r = 0, s_rb_w = 0, s_rb_used = 0;
static SemaphoreHandle_t s_rb_mtx = NULL;

static uint32_t s_sample_rate = 44100;
static char s_current[MUSIC_PATH_MAX] = {0};
static volatile bool s_paused = false;
static volatile uint32_t s_cur_gen = 0;
static volatile bool s_decode_done = false;
static volatile uint8_t s_play_fmt = MUSIC_FMT_MP3;
static volatile uint32_t s_played_bytes = 0;
static volatile uint32_t s_duration_ms = 0;

static TaskHandle_t s_worker = NULL;
static SemaphoreHandle_t s_cmd_sem = NULL;
static char s_play_path[MUSIC_PATH_MAX];

static uint32_t s_pos_q16 = 0;
static volatile int s_volume = 100;
static volatile uint64_t s_skip_bytes = 0;
static volatile uint32_t s_pos_base_ms = 0;
static volatile bool s_stream_mode = false;   /* 外部 PCM 推流模式 */
static volatile uint32_t s_seek_fp_offset = 0;   /* seek：解码起始文件偏移 */
static volatile uint32_t s_seek_header_len = 0;  /* seek：WAV 头长度（先喂头再跳） */
static uint8_t *s_push_conv = NULL;          /* 推流重采样临时缓冲 */

static music_file_t *s_files = NULL;   /* PSRAM 动态分配，省内部 RAM */
static int s_file_count = 0;
static size_t s_file_capacity;
static bool s_scan_full, s_scan_error;

bool music_player_scan_incomplete(void) { return s_scan_full || s_scan_error; }

/* 重采样临时缓冲（任务内单线程使用，放 PSRAM） */
static int16_t *s_stereo_buf = NULL;

/* ---------------- 环形缓冲 ---------------- */
static size_t rb_write(const uint8_t *src, size_t len)
{
    if (len == 0 || s_rb == NULL) {
        return 0;
    }
    xSemaphoreTake(s_rb_mtx, portMAX_DELAY);
    size_t free_sz = RB_SIZE - s_rb_used;
    size_t n = (len < free_sz) ? len : free_sz;
    size_t first = RB_SIZE - s_rb_w;
    if (first > n) {
        first = n;
    }
    memcpy(s_rb + s_rb_w, src, first);
    if (n > first) {
        memcpy(s_rb, src + first, n - first);
    }
    s_rb_w = (s_rb_w + n) % RB_SIZE;
    s_rb_used += n;
    xSemaphoreGive(s_rb_mtx);
    return n;
}

static void rb_write_blocking(const uint8_t *src, size_t len, uint32_t my_gen)
{
    size_t off = 0;
    while (off < len && my_gen == s_cur_gen) {
        size_t n = rb_write(src + off, len - off);
        off += n;
        if (off < len) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static size_t rb_read(uint8_t *dst, size_t len)
{
    if (len == 0 || s_rb == NULL) {
        return 0;
    }
    xSemaphoreTake(s_rb_mtx, portMAX_DELAY);
    size_t n = (len < s_rb_used) ? len : s_rb_used;
    size_t first = RB_SIZE - s_rb_r;
    if (first > n) {
        first = n;
    }
    memcpy(dst, s_rb + s_rb_r, first);
    if (n > first) {
        memcpy(dst + first, s_rb, n - first);
    }
    s_rb_r = (s_rb_r + n) % RB_SIZE;
    s_rb_used -= n;
    xSemaphoreGive(s_rb_mtx);
    return n;
}

static void rb_flush(void)
{
    if (!s_rb_mtx) {
        return;
    }
    xSemaphoreTake(s_rb_mtx, portMAX_DELAY);
    s_rb_r = s_rb_w = s_rb_used = 0;
    xSemaphoreGive(s_rb_mtx);
}

/* ---------------- 重采样（整数定点，线性插值） ---------------- */
static size_t to_stereo_44k(const int16_t *in, size_t frames_in, int in_channels,
                            uint32_t in_rate, uint8_t *out, size_t out_max)
{
    int16_t *stereo = s_stereo_buf;
    size_t frames = frames_in;
    if (frames > 4096) {
        frames = 4096;
    }
    for (size_t i = 0; i < frames; i++) {
        if (in_channels == 2) {
            stereo[i * 2] = in[i * 2];
            stereo[i * 2 + 1] = in[i * 2 + 1];
        } else {
            stereo[i * 2] = in[i];
            stereo[i * 2 + 1] = in[i];
        }
    }

    int16_t *dst = (int16_t *)out;
    size_t max_frames = out_max / 4;

    if (in_rate == OUT_RATE) {
        size_t n = (frames < max_frames) ? frames : max_frames;
        memcpy(out, stereo, n * 4);
        return n * 4;
    }

    const uint32_t step_q16 = (uint32_t)(((uint64_t)in_rate << 16) / OUT_RATE);
    size_t k = 0;
    while (k < max_frames) {
        uint32_t i0 = s_pos_q16 >> 16;
        if (i0 + 1 >= frames) {
            break;
        }
        uint32_t frac = s_pos_q16 & 0xFFFFu;
        int32_t l0 = stereo[i0 * 2], r0 = stereo[i0 * 2 + 1];
        int32_t l1 = stereo[i0 * 2 + 2], r1 = stereo[i0 * 2 + 3];
        dst[k * 2]     = (int16_t)(l0 + (((int64_t)(l1 - l0) * frac) >> 16));
        dst[k * 2 + 1] = (int16_t)(r0 + (((int64_t)(r1 - r0) * frac) >> 16));
        k++;
        s_pos_q16 += step_q16;
    }
    if (s_pos_q16 >= ((uint32_t)frames << 16)) {
        s_pos_q16 -= ((uint32_t)frames << 16);
    } else {
        s_pos_q16 = 0;
    }
    return k * 4;
}

/* ---------------- 文件扫描 ---------------- */
static bool is_media(const char *name, uint8_t *fmt)
{
    size_t l = strlen(name);
    if (l <= 4) {
        return false;
    }
    const char *ext = name + l - 4;
    if (strcasecmp(ext, ".mp3") == 0) {
        *fmt = MUSIC_FMT_MP3;
        return true;
    }
    if (strcasecmp(ext, ".wav") == 0) {
        *fmt = MUSIC_FMT_WAV;
        return true;
    }
    if (l > 5 && strcasecmp(name + l - 5, ".flac") == 0) {
        *fmt = MUSIC_FMT_FLAC;
        return true;
    }
    return false;
}

static void scan_dir(const char *dir, int depth)
{
    if (s_scan_full) {
        return;
    }
    DIR *d = opendir(dir);
    if (!d) {
        s_scan_error = true;
        return;
    }
    struct dirent *ent;
    while (!s_scan_full && (ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        /* 跳过系统配置目录 */
        if (depth == 0 && strcmp(ent->d_name, "config") == 0) {
            continue;
        }
        char path[MUSIC_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (n < 0 || n >= (int)sizeof(path)) {
            s_scan_error = true;
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            s_scan_error = true;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth < 2) {
                scan_dir(path, depth + 1);
            }
            continue;
        }
        uint8_t fmt = MUSIC_FMT_MP3;
        if (is_media(ent->d_name, &fmt)) {
            void *items = media_reserve(s_files, &s_file_capacity, s_file_count, sizeof(*s_files));
            if (!items) { s_scan_full = true; break; }
            s_files = items;
            safe_copy(s_files[s_file_count].path, MUSIC_PATH_MAX, path);
            s_files[s_file_count].size = (uint32_t)st.st_size;
            s_files[s_file_count].fmt = fmt;
            s_file_count++;
        }
    }
    closedir(d);
}

int music_player_scan(void)
{
    int64_t t0 = esp_timer_get_time();
    s_scan_full = s_scan_error = false;
    s_file_count = 0;
    scan_dir(MOUNT_POINT, 0);
    ESP_LOGI(TAG, "扫描完成: %d 首，耗时 %lld ms", s_file_count,
             (long long)((esp_timer_get_time() - t0) / 1000));
    if (music_player_scan_incomplete()) ESP_LOGW(TAG, "Incomplete media index: %d entries", s_file_count);
    return s_file_count;
}

/* ---------------- MP3 时长估算 ---------------- */
static uint32_t mp3_estimate_duration_ms(const char *path)
{
    FILE *fp = resource_open(path);
    if (!fp) {
        return 0;
    }
    uint8_t hdr[10];
    if (fread(hdr, 1, 10, fp) != 10) {
        fclose(fp);
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    uint32_t audio_start = 0;
    if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        audio_start = 10 + (((uint32_t)(hdr[6] & 0x7F) << 21) |
                            ((uint32_t)(hdr[7] & 0x7F) << 14) |
                            ((uint32_t)(hdr[8] & 0x7F) << 7) |
                            ((uint32_t)(hdr[9] & 0x7F)));
    }
    if ((long)audio_start >= fsize) {
        fclose(fp);
        return 0;
    }

    /* 找第一个 MPEG 帧同步头 */
    fseek(fp, (long)audio_start, SEEK_SET);
    static const int br_v1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int br_v2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    uint32_t dur = 0;
    uint8_t b[4];
    while (fread(b, 1, 4, fp) == 4) {
        if (b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) {
            int ver = (b[1] >> 3) & 3;      /* 3=MPEG1, 2=MPEG2, 0=MPEG2.5 */
            int layer = (b[1] >> 1) & 3;
            int bidx = (b[2] >> 4) & 0x0F;
            if (layer == 0 || bidx == 0 || bidx == 15) {
                continue;
            }
            int bitrate = (ver == 3) ? br_v1[bidx] : br_v2[bidx];
            if (bitrate <= 0) {
                continue;
            }
            long audio_bytes = fsize - (long)audio_start;
            dur = (uint32_t)((uint64_t)audio_bytes * 8 / ((uint64_t)bitrate * 1000) * 1000);
            break;
        }
        fseek(fp, -3, SEEK_CUR);
    }
    fclose(fp);
    return dur;
}

/* FLAC STREAMINFO 提供总采样数，长曲目也不需要扫描音频帧。 */
static bool flac_stream_info(FILE *fp, uint32_t *duration_ms, uint32_t *offset)
{
    uint8_t header[42];
    *offset = 0;
    if (fread(header, 1, 10, fp) != 10) return false;
    if (!memcmp(header, "ID3", 3)) {
        for (int i = 6; i < 10; i++)
            if (header[i] & 0x80) return false;
        *offset = 10;
        *offset += ((uint32_t)header[6] << 21) | ((uint32_t)header[7] << 14) |
                   ((uint32_t)header[8] << 7) | header[9];
        if (header[3] == 4 && (header[5] & 0x10)) *offset += 10;
    }
    if (fseek(fp, *offset, SEEK_SET) != 0 ||
        fread(header, 1, sizeof(header), fp) != sizeof(header) ||
        memcmp(header, "fLaC", 4) != 0 || (header[4] & 0x7f) != 0 ||
        header[5] || header[6] || header[7] != 34) return false;
    uint32_t rate = ((uint32_t)header[18] << 12) | ((uint32_t)header[19] << 4) |
                    (header[20] >> 4);
    unsigned channels = ((header[20] >> 1) & 7) + 1;
    unsigned bits = (((header[20] & 1) << 4) | (header[21] >> 4)) + 1;
    uint64_t frames = header[21] & 0xf;
    for (int i = 22; i <= 25; i++) frames = (frames << 8) | header[i];
    if (rate < 8000 || rate > 192000 || channels > 2 ||
        (bits != 16 && bits != 24 && bits != 32)) return false;
    uint64_t ms = frames * 1000 / rate;
    *duration_ms = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    return true;
}

/* ---------------- 工作线程 ---------------- */

/* ---------------- Seek 定位 ---------------- */
static const uint32_t k_mp3_sr[3][3] = {
    {44100, 48000, 32000},   /* MPEG1 */
    {22050, 24000, 16000},   /* MPEG2 */
    {11025, 12000, 8000},    /* MPEG2.5 */
};

/* 从估算位置向后扫描找 MP3 帧同步；成功返回文件偏移，*base_ms_out 为定位到的实际时间 */
static uint32_t mp3_seek_offset(const char *path, uint32_t target_ms, uint32_t dur_ms, uint32_t *base_ms_out)
{
    if (dur_ms == 0) {
        return 0;
    }
    FILE *fp = resource_open(path);
    if (!fp) {
        return 0;
    }
    uint8_t hdr[10];
    if (fread(hdr, 1, 10, fp) != 10) {
        fclose(fp);
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    uint32_t audio_start = 0;
    if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        audio_start = 10 + (((uint32_t)(hdr[6] & 0x7F) << 21) |
                            ((uint32_t)(hdr[7] & 0x7F) << 14) |
                            ((uint32_t)(hdr[8] & 0x7F) << 7) |
                            ((uint32_t)(hdr[9] & 0x7F)));
    }
    if ((long)audio_start >= fsize - 4) {
        fclose(fp);
        return 0;
    }
    uint64_t abytes = (uint64_t)fsize - audio_start;
    uint64_t est = audio_start + abytes * target_ms / dur_ms;
    if (est > (uint64_t)fsize - 4) {
        est = (uint64_t)fsize - 4;
    }
    static const int br_v1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int br_v2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    uint8_t buf[4096];
    uint32_t found = 0;
    uint64_t read_pos = est;
    fseek(fp, (long)est, SEEK_SET);
    const uint32_t SCAN_MAX = 512 * 1024;
    uint32_t scanned = 0;
    while (scanned < SCAN_MAX) {
        size_t n = fread(buf, 1, sizeof(buf), fp);
        if (n < 4) {
            break;
        }
        for (size_t i = 0; i + 4 <= n; i++) {
            if (buf[i] != 0xFF || (buf[i + 1] & 0xE0) != 0xE0) {
                continue;
            }
            int ver = (buf[i + 1] >> 3) & 3;
            int layer = (buf[i + 1] >> 1) & 3;
            int bidx = (buf[i + 2] >> 4) & 0x0F;
            int sidx = (buf[i + 2] >> 2) & 3;
            int pad = (buf[i + 2] >> 1) & 1;
            if (ver == 1 || layer == 0 || bidx == 0 || bidx == 15 || sidx >= 3) {
                continue;
            }
            int br = (ver == 3) ? br_v1[bidx] : br_v2[bidx];
            if (br <= 0) {
                continue;
            }
            int sr = k_mp3_sr[(ver == 3) ? 0 : (ver == 2 ? 1 : 2)][sidx];
            int flen;
            if (layer == 3) {                 /* Layer I */
                flen = (12 * br * 1000 / sr + pad) * 4;
            } else if (layer == 1) {          /* Layer III */
                flen = ((ver == 3) ? 144 : 72) * br * 1000 / sr + pad;
            } else {                          /* Layer II */
                flen = 144 * br * 1000 / sr + pad;
            }
            if (flen < 24 || flen > 8192) {
                continue;
            }
            uint64_t off = read_pos + i;
            /* 校验下一帧同步，避免误判 */
            long save = ftell(fp);
            uint8_t nb[4];
            fseek(fp, (long)(off + flen), SEEK_SET);
            bool ok2 = (fread(nb, 1, 4, fp) == 4 && nb[0] == 0xFF && (nb[1] & 0xE0) == 0xE0);
            fseek(fp, save, SEEK_SET);
            if (!ok2) {
                continue;
            }
            found = (uint32_t)off;
            break;
        }
        if (found) {
            break;
        }
        read_pos += n;
        scanned += (uint32_t)n;
    }
    fclose(fp);
    if (!found) {
        return 0;
    }
    *base_ms_out = (uint32_t)(((uint64_t)found - audio_start) * dur_ms / abytes);
    return found;
}

/* WAV：解析头部找到 data 块，按字节比例跳转（块对齐）。成功返回 true */
static bool wav_seek_offset(const char *path, uint32_t target_ms, uint32_t dur_ms,
                            uint32_t *hdr_len, uint32_t *pcm_off, uint32_t *base_ms_out)
{
    if (dur_ms == 0) {
        return false;
    }
    FILE *fp = resource_open(path);
    if (!fp) {
        return false;
    }
    uint8_t h12[12];
    if (fread(h12, 1, 12, fp) != 12 || memcmp(h12, "RIFF", 4) != 0 || memcmp(h12 + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return false;
    }
    uint32_t block_align = 4;
    uint64_t data_off = 0, data_size = 0;
    while (true) {
        uint8_t ch[8];
        if (fread(ch, 1, 8, fp) != 8) {
            break;
        }
        uint32_t sz = (uint32_t)ch[4] | ((uint32_t)ch[5] << 8) |
                      ((uint32_t)ch[6] << 16) | ((uint32_t)ch[7] << 24);
        if (memcmp(ch, "fmt ", 4) == 0) {
            uint8_t fm[16];
            size_t want = (sz < 16) ? sz : 16;
            size_t n = fread(fm, 1, want, fp);
            if (n >= 14) {
                uint32_t ba = (uint32_t)fm[12] | ((uint32_t)fm[13] << 8);
                if (ba > 0) {
                    block_align = ba;
                }
            }
            if (sz > n) {
                fseek(fp, (long)(sz - n + (sz & 1)), SEEK_CUR);
            }
        } else if (memcmp(ch, "data", 4) == 0) {
            data_off = (uint64_t)ftell(fp);
            data_size = sz;
            break;
        } else {
            fseek(fp, (long)(sz + (sz & 1)), SEEK_CUR);
        }
    }
    long fsize = 0;
    fseek(fp, 0, SEEK_END);
    fsize = ftell(fp);
    fclose(fp);
    if (data_off == 0 || fsize <= 0) {
        return false;
    }
    if (data_size == 0 || data_off + data_size > (uint64_t)fsize) {
        data_size = (uint64_t)fsize - data_off;
    }
    if (data_size == 0) {
        return false;
    }
    uint64_t off = data_size * target_ms / dur_ms;
    off -= off % block_align;
    if (off > data_size) {
        off = data_size;
    }
    *hdr_len = (uint32_t)data_off;
    *pcm_off = (uint32_t)(data_off + off);
    *base_ms_out = (uint32_t)(off * dur_ms / data_size);
    return true;
}

static bool grow_pcm_buffer(uint8_t **buffer, uint32_t *capacity, uint32_t needed)
{
    if (needed <= *capacity || needed > PCM_DECODE_LIMIT) return false;
    uint8_t *larger = ps_malloc(needed);
    if (!larger) return false;
    free(*buffer);
    *buffer = larger;
    *capacity = needed;
    return true;
}

/* 24 位 PCM 为三字节小端，32 位为四字节小端。取最高 16 位送给 A2DP。 */
static void emit_pcm(const uint8_t *pcm, size_t bytes, uint8_t bits, uint8_t channels,
                     uint32_t rate, uint8_t *conv, int16_t *samples, uint64_t *skip,
                     uint32_t generation)
{
    unsigned sample_bytes = bits / 8;
    unsigned frame_bytes = sample_bytes * channels;
    while (bytes >= frame_bytes && generation == s_cur_gen) {
        size_t frames = bytes / frame_bytes;
        if (frames > PCM_CONVERT_FRAMES) frames = PCM_CONVERT_FRAMES;
        const int16_t *input = (const int16_t *)pcm;
        if (bits != 16) {
            for (size_t i = 0; i < frames * channels; i++) {
                if (bits == 8) {
                    samples[i] = ((int)pcm[i] - 128) * 256;
                    continue;
                }
                const uint8_t *sample = pcm + (i + 1) * sample_bytes - 2;
                samples[i] = (int16_t)((uint16_t)sample[0] | ((uint16_t)sample[1] << 8));
            }
            input = samples;
        }
        size_t size = to_stereo_44k(input, frames, channels, rate, conv, 64 * 1024);
        size_t drop = *skip < size ? (size_t)*skip : size;
        *skip -= drop;
        if (size > drop) rb_write_blocking(conv + drop, size - drop, generation);
        pcm += frames * frame_bytes;
        bytes -= frames * frame_bytes;
    }
}

static void worker_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "worker started");
    while (1) {
        if (xSemaphoreTake(s_cmd_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        uint32_t my_gen = s_cur_gen;
        if (s_play_path[0] == 0) {
            continue;
        }
        FILE *fp = resource_open(s_play_path);
        if (!fp) {
            ESP_LOGE(TAG, "打开失败: %s", s_play_path);
            s_decode_done = true;
            continue;
        }

        uint8_t format = s_play_fmt;
        esp_audio_simple_dec_cfg_t cfg = {
            .dec_type = (format == MUSIC_FMT_FLAC) ? ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC
                      : (format == MUSIC_FMT_WAV)  ? ESP_AUDIO_SIMPLE_DEC_TYPE_WAV
                                                       : ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
            .dec_cfg = NULL,
            .cfg_size = 0,
            .use_frame_dec = false,
        };
        esp_audio_simple_dec_handle_t dec = NULL;
        if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
            ESP_LOGE(TAG, "解码器打开失败");
            fclose(fp);
            s_decode_done = true;
            continue;
        }

        uint8_t *inbuf = ps_malloc(FILE_CHUNK);
        uint32_t out_capacity = PCM_OUT_MAX;
        uint8_t *outbuf = ps_malloc(out_capacity);
        uint8_t *conv = ps_malloc(64 * 1024);
        if (!inbuf || !outbuf || !conv) {
            free(inbuf);
            free(outbuf);
            free(conv);
            esp_audio_simple_dec_close(dec);
            fclose(fp);
            s_decode_done = true;
            continue;
        }

        uint32_t rate = 44100;
        uint8_t ch = 2;
        uint8_t bits = 16;
        int16_t *samples = NULL;
        bool info_ok = false;
        s_pos_q16 = 0;
        rb_flush();
        uint64_t skip = s_skip_bytes;
        uint32_t fp_off = s_seek_fp_offset;
        uint32_t hdr_len = s_seek_header_len;
        if (fp_off > 0) {
            if (format != MUSIC_FMT_FLAC) skip = 0;
            if (hdr_len > 0) {
                /* WAV：先从头喂文件头给解码器，再从 data 偏移继续 */
                fseek(fp, 0, SEEK_SET);
                uint32_t rem = hdr_len;
                while (rem > 0 && my_gen == s_cur_gen) {
                    uint32_t want = (rem < FILE_CHUNK) ? rem : FILE_CHUNK;
                    size_t hn = fread(inbuf, 1, want, fp);
                    perf_media_read(hn);
                    if (hn == 0) {
                        break;
                    }
                    rem -= (uint32_t)hn;
                    esp_audio_simple_dec_raw_t hraw = { .buffer = inbuf, .len = hn, .eos = false };
                    while (hraw.len > 0 && my_gen == s_cur_gen) {
                        esp_audio_simple_dec_out_t hout = { .buffer = outbuf, .len = out_capacity };
                        esp_audio_err_t herr = esp_audio_simple_dec_process(dec, &hraw, &hout);
                        if (herr == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                            if (!grow_pcm_buffer(&outbuf, &out_capacity, hout.needed_size)) break;
                            continue;
                        }
                        if (herr != ESP_AUDIO_ERR_OK || hraw.consumed == 0) {
                            break;
                        }
                        hraw.buffer += hraw.consumed;
                        hraw.len -= hraw.consumed;
                    }
                }
            }
            if (my_gen == s_cur_gen && fseek(fp, (long)fp_off, SEEK_SET) != 0) {
                ESP_LOGE(TAG, "seek 定位失败: %lu", (unsigned long)fp_off);
            }
        }

        bool failed = false;
        while (!failed && my_gen == s_cur_gen) {
            size_t n = fread(inbuf, 1, FILE_CHUNK, fp);
            perf_media_read(n);
            if (!n) break;
            bool eos = feof(fp);
            /* 当文件大小正好是读取块的整数倍，fread 尚未设置 EOF。 */
            if (format == MUSIC_FMT_FLAC && n == FILE_CHUNK) {
                int next = fgetc(fp);
                eos = next == EOF;
                if (!eos) ungetc(next, fp);
            }
            esp_audio_simple_dec_raw_t raw = { .buffer = inbuf, .len = n, .eos = eos };
            while (raw.len > 0 && my_gen == s_cur_gen) {
                esp_audio_simple_dec_out_t out = { .buffer = outbuf, .len = out_capacity };
                raw.consumed = 0;
                esp_audio_err_t err = esp_audio_simple_dec_process(dec, &raw, &out);
                if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH &&
                    grow_pcm_buffer(&outbuf, &out_capacity, out.needed_size)) continue;
                if (err != ESP_AUDIO_ERR_OK || raw.consumed > raw.len || out.decoded_size > out_capacity) {
                    ESP_LOGW(TAG, "音频解码失败 fmt=%u err=%d", format, err);
                    failed = true;
                    break;
                }
                if (out.decoded_size && !info_ok) {
                    esp_audio_simple_dec_info_t info = {0};
                    if (esp_audio_simple_dec_get_info(dec, &info) != ESP_AUDIO_ERR_OK ||
                        info.sample_rate < 8000 || info.sample_rate > 192000 ||
                        (info.channel != 1 && info.channel != 2) ||
                        (info.bits_per_sample != 8 && info.bits_per_sample != 16 &&
                         info.bits_per_sample != 24 && info.bits_per_sample != 32)) {
                        ESP_LOGW(TAG, "不支持的 PCM 参数");
                        failed = true;
                        break;
                    }
                    rate = info.sample_rate;
                    ch = info.channel;
                    bits = info.bits_per_sample;
                    s_sample_rate = rate;
                    if (bits != 16) samples = ps_malloc(PCM_CONVERT_FRAMES * ch * sizeof(*samples));
                    if (bits != 16 && !samples) {
                        failed = true;
                        break;
                    }
                    ESP_LOGI(TAG, "PCM fmt=%u %lu Hz %u bit %u ch", format,
                             (unsigned long)rate, bits, ch);
                    info_ok = true;
                }
                if (out.decoded_size) {
                    emit_pcm(outbuf, out.decoded_size, bits, ch, rate, conv, samples, &skip, my_gen);
                }
                if (!raw.consumed && !out.decoded_size) {
                    ESP_LOGW(TAG, "音频解码未消费输入 fmt=%u", format);
                    failed = true;
                    break;
                }
                raw.buffer += raw.consumed;
                raw.len -= raw.consumed;
            }
            if (eos) break;
        }

        free(inbuf);
        free(outbuf);
        free(conv);
        free(samples);
        esp_audio_simple_dec_close(dec);
        fclose(fp);
        if (my_gen == s_cur_gen) {
            s_decode_done = true;
        }
    }
}

/* ---------------- 对外接口 ---------------- */
esp_err_t music_player_init(void)
{
    s_rb = ps_malloc(RB_SIZE);
    s_stereo_buf = ps_malloc(sizeof(int16_t) * 4096 * 2);
    s_rb_mtx = xSemaphoreCreateMutex();
    s_cmd_sem = xSemaphoreCreateBinary();
    if (!s_rb || !s_stereo_buf || !s_rb_mtx || !s_cmd_sem) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "音频流缓冲: PCM ring=%uKB(~%ums), SD 读取块=%uKB",
             (unsigned)(RB_SIZE / 1024),
             (unsigned)((uint64_t)RB_SIZE * 1000 / (OUT_RATE * 4)),
             (unsigned)(FILE_CHUNK / 1024));

    esp_audio_dec_register_default();
    esp_audio_simple_dec_register_default();

    music_player_scan();

    static StaticTask_t s_worker_tcb;
    StackType_t *stack = heap_caps_malloc(10240, MALLOC_CAP_SPIRAM);
    if (stack) {
        s_worker = xTaskCreateStatic(worker_task, "music_wk", 10240, NULL, 5, stack, &s_worker_tcb);
        if (!s_worker) {
            return ESP_ERR_NO_MEM;
        }
    } else if (xTaskCreate(worker_task, "music_wk", 10240, NULL, 5, &s_worker) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

const music_file_t *music_player_files(int *count)
{
    if (count) {
        *count = s_file_count;
    }
    return s_files;
}

int music_player_list(music_file_t *out, int max)
{
    int n = (s_file_count < max) ? s_file_count : max;
    if (out) {
        memcpy(out, s_files, sizeof(music_file_t) * n);
    }
    return n;
}

static esp_err_t music_player_start(const char *path, uint32_t start_ms, bool file_seek)
{
    uint8_t format;
    if (!path || !s_cmd_sem || !is_media(path, &format)) return ESP_ERR_INVALID_ARG;

    uint32_t dur = 0;
    uint32_t start_offset = 0;
    if (format == MUSIC_FMT_FLAC) {
        FILE *fp = resource_open(path);
        if (!fp) return ESP_ERR_NOT_FOUND;
        bool valid = flac_stream_info(fp, &dur, &start_offset);
        fclose(fp);
        if (!valid) {
            ESP_LOGW(TAG, "不支持的 FLAC 文件头或音频参数: %s", path);
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (dur && start_ms > dur) start_ms = dur;
    } else if (format == MUSIC_FMT_MP3) {
        dur = mp3_estimate_duration_ms(path);
    }

    s_cur_gen++;
    rb_flush();
    s_stream_mode = false;
    s_decode_done = false;
    s_played_bytes = 0;
    s_pos_q16 = 0;
    uint64_t start_frames = (uint64_t)start_ms * OUT_RATE / 1000;
    s_seek_fp_offset = start_offset;
    s_seek_header_len = 0;
    s_skip_bytes = (!file_seek || format == MUSIC_FMT_FLAC) ? start_frames * 4 : 0;
    s_pos_base_ms = (uint32_t)(start_frames * 1000 / OUT_RATE);

    safe_copy(s_play_path, sizeof(s_play_path), path);
    s_play_fmt = format;
    safe_copy(s_current, sizeof(s_current), path);
    s_paused = false;

    s_duration_ms = dur;

    if (file_seek && dur > 0) {
        uint32_t actual_base = start_ms;
        if (s_play_fmt == MUSIC_FMT_MP3) {
            uint32_t off = mp3_seek_offset(path, start_ms, dur, &actual_base);
            if (off > 0) {
                s_seek_fp_offset = off;
                s_skip_bytes = 0;
                s_pos_base_ms = actual_base;
            }
        } else if (s_play_fmt == MUSIC_FMT_WAV) {
            uint32_t hlen = 0, poff = 0;
            if (wav_seek_offset(path, start_ms, dur, &hlen, &poff, &actual_base)) {
                s_seek_header_len = hlen;
                s_seek_fp_offset = poff;
                s_skip_bytes = 0;
                s_pos_base_ms = actual_base;
            }
        }
        ESP_LOGI(TAG, "seek %lu ms: fmt=%u fileoff=%lu hdr=%lu base=%lu ms",
                 (unsigned long)start_ms, (unsigned)s_play_fmt,
                 (unsigned long)s_seek_fp_offset, (unsigned long)s_seek_header_len,
                 (unsigned long)s_pos_base_ms);
    }

    xSemaphoreGive(s_cmd_sem);
    ESP_LOGI(TAG, "播放: %s (时长 %lu ms, 起始 %lu ms)", path,
             (unsigned long)dur, (unsigned long)start_ms);
    return ESP_OK;
}

esp_err_t music_player_play_from(const char *path, uint32_t start_ms)
{
    return music_player_start(path, start_ms, false);
}

esp_err_t music_player_play(const char *path)
{
    return music_player_play_from(path, 0);
}

esp_err_t music_player_seek(uint32_t ms)
{
    if (s_current[0] == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    bool paused = s_paused;
    uint32_t dur = s_duration_ms;
    char path[MUSIC_PATH_MAX];
    safe_copy(path, sizeof(path), s_current);
    esp_err_t e = music_player_start(path, ms, true);
    if (e == ESP_OK) {
        s_paused = paused;
        if (dur > 0 && s_duration_ms == 0) {
            s_duration_ms = dur;
        }
    }
    return e;
}

void music_player_set_volume(int percent)
{
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    s_volume = percent;
    ESP_LOGI(TAG, "音量: %d%%", percent);
}

int music_player_get_volume(void)
{
    return s_volume;
}

void music_player_set_pause(bool pause)
{
    s_paused = pause;
}

bool music_player_is_paused(void)
{
    return s_paused;
}

const char *music_player_current(void)
{
    return s_current;
}

uint32_t music_player_position_ms(void)
{
    return s_pos_base_ms + (uint32_t)((uint64_t)s_played_bytes * 1000 / (OUT_RATE * 4));
}

uint32_t music_player_duration_ms(void)
{
    return s_duration_ms;
}

void music_player_set_duration_ms(uint32_t ms)
{
    if (ms > 0) {
        s_duration_ms = ms;
    }
}

bool music_player_finished(void)
{
    return s_decode_done && s_rb_used == 0;
}

int32_t music_player_read(uint8_t *buf, int32_t len)
{
    if (buf == NULL || len <= 0) {
        return 0;
    }
    if (s_paused) {
        memset(buf, 0, (size_t)len);
        return len;
    }
    size_t got = rb_read(buf, (size_t)len);
    s_played_bytes += (uint32_t)got;
    if (got < (size_t)len) {
        memset(buf + got, 0, (size_t)len - got);
    }
    if (got > 0 && s_volume != 100) {
        int16_t *pcm = (int16_t *)buf;
        size_t n = got / 2;
        int v = s_volume;
        for (size_t i = 0; i < n; i++) {
            pcm[i] = (int16_t)((int)pcm[i] * v / 100);
        }
    }
    return len;
}

void music_player_get_format(uint32_t *sample_rate, uint8_t *channels)
{
    if (sample_rate) {
        *sample_rate = OUT_RATE;
    }
    if (channels) {
        *channels = 2;
    }
}

/* ---- 外部 PCM 推流（视频播放器等） ---- */
void music_player_begin_stream(void)
{
    s_cur_gen++;
    rb_flush();
    s_decode_done = true;
    s_paused = false;
    s_stream_mode = true;
    s_play_path[0] = 0;
    s_current[0] = 0;
    s_played_bytes = 0;
    s_duration_ms = 0;
    s_pos_q16 = 0;
    s_skip_bytes = 0;
    s_pos_base_ms = 0;
}

void music_player_end_stream(void)
{
    s_stream_mode = false;
}

bool music_player_push_pcm(const int16_t *pcm, size_t frames, uint32_t rate, uint8_t channels)
{
    if (!s_stream_mode || !pcm || frames == 0 || channels == 0) {
        return false;
    }
    if (!s_push_conv) {
        s_push_conv = ps_malloc(64 * 1024);
        if (!s_push_conv) {
            return false;
        }
    }
    uint32_t gen = s_cur_gen;
    size_t off = 0;
    while (off < frames) {
        size_t n = frames - off;
        if (n > 4096) {
            n = 4096;
        }
        size_t bytes = to_stereo_44k(pcm + off * channels, n, channels, rate, s_push_conv, 64 * 1024);
        if (bytes) {
            rb_write_blocking(s_push_conv, bytes, gen);
        }
        off += n;
        if (gen != s_cur_gen || !s_stream_mode) {
            return false;
        }
    }
    return gen == s_cur_gen && s_stream_mode;
}

uint32_t music_player_buffer_bytes(void)
{
    if (!s_rb_mtx) {
        return 0;
    }
    xSemaphoreTake(s_rb_mtx, portMAX_DELAY);
    uint32_t used = (uint32_t)s_rb_used;
    xSemaphoreGive(s_rb_mtx);
    return used;
}

void music_player_stop(void)
{
    s_cur_gen++;
    s_stream_mode = false;
    rb_flush();
    s_decode_done = true;
    s_paused = false;
    s_play_path[0] = 0;
    s_current[0] = 0;
    s_played_bytes = 0;
    s_duration_ms = 0;
    s_skip_bytes = 0;
    s_pos_base_ms = 0;
}
