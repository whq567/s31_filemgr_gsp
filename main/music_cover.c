/*
 * 硬件 JPEG 封面解码 + 缩放
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "driver/jpeg_decode.h"
#include "lvgl.h"
#include "music_cover.h"

static const char *TAG = "music_cover";

typedef struct {
    int marker;
    int width;
    int height;
    int nf;
    int h0, v0;
} sof_info_t;

static bool jpeg_parse_sof(const uint8_t *d, size_t n, sof_info_t *out)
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
        uint16_t len = ((uint16_t)d[i + 2] << 8) | d[i + 3];
        if (m >= 0xC0 && m <= 0xC3) {
            if (i + 12 > n) {
                return false;
            }
            out->marker = m;
            out->height = ((uint16_t)d[i + 5] << 8) | d[i + 6];
            out->width  = ((uint16_t)d[i + 7] << 8) | d[i + 8];
            out->nf     = d[i + 9];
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

static size_t jpeg_find_sof_height_offset(const uint8_t *d, size_t n)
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
        uint16_t len = ((uint16_t)d[i + 2] << 8) | d[i + 3];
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

uint8_t *music_cover_decode_jpeg(const uint8_t *data, size_t len, uint32_t *w, uint32_t *h)
{
    if (!data || len < 4) {
        return NULL;
    }
    uint8_t *in_buf = NULL;
    size_t in_alloc = 0;
    jpeg_decode_memory_alloc_cfg_t in_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
    };
    in_buf = (uint8_t *)jpeg_alloc_decoder_mem(len, &in_cfg, &in_alloc);
    if (!in_buf) {
        return NULL;
    }
    memcpy(in_buf, data, len);

    jpeg_decode_picture_info_t info = {0};
    esp_err_t e = jpeg_decoder_get_info(in_buf, len, &info);
    if (e != ESP_OK || info.width == 0 || info.height == 0) {
        heap_caps_free(in_buf);
        return NULL;
    }
    uint32_t iw = info.width, ih = info.height;

    /* 硬件要求 width*height 能被 8 整除：把高度向下取整到 8 的倍数 */
    if (((uint64_t)iw * ih) % 8 != 0) {
        size_t hoff = jpeg_find_sof_height_offset(in_buf, len);
        uint32_t h2 = ih & ~7u;
        if (hoff && h2 >= 8) {
            in_buf[hoff] = (uint8_t)(h2 >> 8);
            in_buf[hoff + 1] = (uint8_t)(h2 & 0xFF);
            jpeg_decode_picture_info_t info2 = {0};
            if (jpeg_decoder_get_info(in_buf, len, &info2) == ESP_OK) {
                iw = info2.width;
                ih = info2.height;
            }
        }
        if (((uint64_t)iw * ih) % 8 != 0) {
            heap_caps_free(in_buf);
            return NULL;
        }
    }

    sof_info_t sof = {0};
    jpeg_parse_sof(in_buf, len, &sof);
    uint32_t mcu_w = 8, mcu_h = 8;
    if (sof.nf == 1) {
        mcu_w = 8; mcu_h = 8;
    } else if (sof.h0 == 2 && sof.v0 == 2) {
        mcu_w = 16; mcu_h = 16;
    } else if (sof.h0 == 2 && sof.v0 == 1) {
        mcu_w = 16; mcu_h = 8;
    }
    uint32_t aw = (iw + mcu_w - 1) / mcu_w * mcu_w;
    uint32_t ah = (ih + mcu_h - 1) / mcu_h * mcu_h;
    uint32_t out_size = aw * ah * 2;
    out_size = (out_size + 127u) & ~127u;

    jpeg_decode_memory_alloc_cfg_t out_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t out_alloc = 0;
    uint8_t *out_buf = (uint8_t *)jpeg_alloc_decoder_mem(out_size, &out_cfg, &out_alloc);
    if (!out_buf) {
        heap_caps_free(in_buf);
        return NULL;
    }

    jpeg_decode_engine_cfg_t eng = { .intr_priority = 0, .timeout_ms = 3000 };
    jpeg_decoder_handle_t dec = NULL;
    e = jpeg_new_decoder_engine(&eng, &dec);
    if (e != ESP_OK) {
        heap_caps_free(out_buf);
        heap_caps_free(in_buf);
        return NULL;
    }
    jpeg_decode_cfg_t cfg = {
        .output_format = (sof.nf == 1) ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t got = 0;
    e = jpeg_decoder_process(dec, &cfg, in_buf, len, out_buf, out_size, &got);
    jpeg_del_decoder_engine(dec);
    if (e != ESP_OK || got == 0) {
        ESP_LOGE(TAG, "封面 JPEG 解码失败: %s (in=%lux%lu out=%lu)", esp_err_to_name(e),
                 (unsigned long)iw, (unsigned long)ih, (unsigned long)out_size);
        heap_caps_free(out_buf);
        heap_caps_free(in_buf);
        return NULL;
    }

    if (sof.nf == 1) {
        /* 灰度转 RGB565（原位从后往前，避免覆盖） */
        uint8_t *rgb = heap_caps_malloc((size_t)iw * ih * 2, MALLOC_CAP_SPIRAM);
        if (!rgb) {
            heap_caps_free(out_buf);
            heap_caps_free(in_buf);
            return NULL;
        }
        for (uint32_t yy = 0; yy < ih; yy++) {
            for (uint32_t xx = 0; xx < iw; xx++) {
                uint8_t g = out_buf[yy * iw + xx];
                uint16_t c = (uint16_t)(((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3));
                rgb[(yy * iw + xx) * 2] = (uint8_t)(c & 0xFF);
                rgb[(yy * iw + xx) * 2 + 1] = (uint8_t)(c >> 8);
            }
        }
        heap_caps_free(out_buf);
        out_buf = rgb;
        got = iw * ih * 2;
    }

    /* 压缩行宽：aw → iw */
    if (aw != iw) {
        for (uint32_t y = 0; y < ih; y++) {
            memmove(out_buf + (size_t)y * iw * 2,
                    out_buf + (size_t)y * aw * 2,
                    (size_t)iw * 2);
        }
        got = iw * ih * 2;
    }

#if LV_COLOR_16_SWAP
    {
        uint8_t *p2 = out_buf;
        for (uint32_t i = 0; i + 1 < got; i += 2) {
            uint8_t t = p2[i];
            p2[i] = p2[i + 1];
            p2[i + 1] = t;
        }
    }
#endif

    heap_caps_free(in_buf);
    if (w) {
        *w = iw;
    }
    if (h) {
        *h = ih;
    }
    return out_buf;
}

void music_cover_free(uint8_t *buf)
{
    if (buf) {
        heap_caps_free(buf);
    }
}

uint8_t *music_cover_scale(const uint8_t *src, uint32_t sw, uint32_t sh,
                           uint32_t max_w, uint32_t max_h,
                           uint32_t *ow, uint32_t *oh)
{
    if (!src || sw == 0 || sh == 0) {
        return NULL;
    }
    uint32_t dw = sw, dh = sh;
    if (sw > max_w) {
        dw = max_w;
        dh = (uint32_t)((uint64_t)sh * max_w / sw);
    }
    if (dh > max_h) {
        dh = max_h;
        dw = (uint32_t)((uint64_t)sw * max_h / sh);
    }
    if (dw < 1) {
        dw = 1;
    }
    if (dh < 1) {
        dh = 1;
    }
    if (dw == sw && dh == sh) {
        return NULL;   /* 无需缩放 */
    }
    uint8_t *dst = heap_caps_malloc((size_t)dw * dh * 2, MALLOC_CAP_SPIRAM);
    if (!dst) {
        return NULL;
    }
    for (uint32_t yy = 0; yy < dh; yy++) {
        uint32_t sy = (uint32_t)((uint64_t)yy * sh / dh);
        for (uint32_t xx = 0; xx < dw; xx++) {
            uint32_t sx = (uint32_t)((uint64_t)xx * sw / dw);
            const uint8_t *sp = src + ((size_t)sy * sw + sx) * 2;
            uint8_t *dp = dst + ((size_t)yy * dw + xx) * 2;
            dp[0] = sp[0];
            dp[1] = sp[1];
        }
    }
    if (ow) {
        *ow = dw;
    }
    if (oh) {
        *oh = dh;
    }
    return dst;
}

/* ---------------- bilinear scaling / blur (theme support) ---------------- */

static inline uint16_t rgb565_load(const uint8_t *p)
{
    uint16_t v = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
#if LV_COLOR_16_SWAP
    v = (uint16_t)((v << 8) | (v >> 8));
#endif
    return v;
}

static inline void rgb565_store(uint8_t *p, uint16_t v)
{
#if LV_COLOR_16_SWAP
    v = (uint16_t)((v << 8) | (v >> 8));
#endif
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static inline void rgb565_unpack(uint16_t v, int *r, int *g, int *b)
{
    *r = (v >> 11) & 0x1F;
    *g = (v >> 5) & 0x3F;
    *b = v & 0x1F;
}

static inline uint16_t rgb565_pack(int r, int g, int b)
{
    if (r < 0) r = 0;
    if (r > 31) r = 31;
    if (g < 0) g = 0;
    if (g > 63) g = 63;
    if (b < 0) b = 0;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Bilinear scale of a source region. sx0/sy0/src_w/src_h are in source pixels. */
static uint8_t *scale_bilinear_region(const uint8_t *src, uint32_t sw, uint32_t sh,
                                      uint32_t dw, uint32_t dh,
                                      float sx0, float sy0, float src_w, float src_h)
{
    if (!src || sw == 0 || sh == 0 || dw == 0 || dh == 0 || src_w <= 0.0f || src_h <= 0.0f) {
        return NULL;
    }
    uint8_t *dst = heap_caps_malloc((size_t)dw * dh * 2, MALLOC_CAP_SPIRAM);
    if (!dst) {
        return NULL;
    }

    for (uint32_t y = 0; y < dh; y++) {
        float fy = sy0 + (((float)y + 0.5f) * src_h / (float)dh) - 0.5f;
        if (fy < sy0) {
            fy = sy0;
        }
        float fy_max = sy0 + src_h - 1.0f;
        if (fy > fy_max) {
            fy = fy_max;
        }
        int y0 = (int)fy;
        if (y0 < 0) {
            y0 = 0;
        }
        if (y0 > (int)sh - 1) {
            y0 = (int)sh - 1;
        }
        int y1 = (y0 + 1 < (int)sh) ? (y0 + 1) : y0;
        float ay = fy - (float)y0;

        for (uint32_t x = 0; x < dw; x++) {
            float fx = sx0 + (((float)x + 0.5f) * src_w / (float)dw) - 0.5f;
            if (fx < sx0) {
                fx = sx0;
            }
            float fx_max = sx0 + src_w - 1.0f;
            if (fx > fx_max) {
                fx = fx_max;
            }
            int x0 = (int)fx;
            if (x0 < 0) {
                x0 = 0;
            }
            if (x0 > (int)sw - 1) {
                x0 = (int)sw - 1;
            }
            int x1 = (x0 + 1 < (int)sw) ? (x0 + 1) : x0;
            float ax = fx - (float)x0;

            uint16_t p00 = rgb565_load(src + ((size_t)y0 * sw + x0) * 2);
            uint16_t p10 = rgb565_load(src + ((size_t)y0 * sw + x1) * 2);
            uint16_t p01 = rgb565_load(src + ((size_t)y1 * sw + x0) * 2);
            uint16_t p11 = rgb565_load(src + ((size_t)y1 * sw + x1) * 2);

            int r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
            rgb565_unpack(p00, &r00, &g00, &b00);
            rgb565_unpack(p10, &r10, &g10, &b10);
            rgb565_unpack(p01, &r01, &g01, &b01);
            rgb565_unpack(p11, &r11, &g11, &b11);

            float rt = (float)r00 + ((float)(r10 - r00) * ax);
            float gt = (float)g00 + ((float)(g10 - g00) * ax);
            float bt = (float)b00 + ((float)(b10 - b00) * ax);
            float rb = (float)r01 + ((float)(r11 - r01) * ax);
            float gb = (float)g01 + ((float)(g11 - g01) * ax);
            float bb = (float)b01 + ((float)(b11 - b01) * ax);

            int rr = (int)(rt + ((rb - rt) * ay) + 0.5f);
            int gg = (int)(gt + ((gb - gt) * ay) + 0.5f);
            int bl = (int)(bt + ((bb - bt) * ay) + 0.5f);

            rgb565_store(dst + ((size_t)y * dw + x) * 2, rgb565_pack(rr, gg, bl));
        }
    }
    return dst;
}

uint8_t *music_cover_scale_fit(const uint8_t *src, uint32_t sw, uint32_t sh,
                               uint32_t max_w, uint32_t max_h, bool allow_upscale,
                               uint32_t *ow, uint32_t *oh)
{
    if (!src || sw == 0 || sh == 0 || max_w == 0 || max_h == 0) {
        return NULL;
    }
    float sx = (float)max_w / (float)sw;
    float sy = (float)max_h / (float)sh;
    float s = (sx < sy) ? sx : sy;
    if (!allow_upscale && s > 1.0f) {
        s = 1.0f;
    }
    uint32_t dw = (uint32_t)((float)sw * s + 0.5f);
    uint32_t dh = (uint32_t)((float)sh * s + 0.5f);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (dw > max_w) dw = max_w;
    if (dh > max_h) dh = max_h;
    if (dw == sw && dh == sh) {
        if (ow) *ow = sw;
        if (oh) *oh = sh;
        return NULL;
    }
    uint8_t *dst = scale_bilinear_region(src, sw, sh, dw, dh, 0.0f, 0.0f, (float)sw, (float)sh);
    if (dst) {
        if (ow) *ow = dw;
        if (oh) *oh = dh;
    }
    return dst;
}

uint8_t *music_cover_scale_fill(const uint8_t *src, uint32_t sw, uint32_t sh,
                                uint32_t dst_w, uint32_t dst_h,
                                uint32_t *ow, uint32_t *oh)
{
    if (!src || sw == 0 || sh == 0 || dst_w == 0 || dst_h == 0) {
        return NULL;
    }
    float sx = (float)dst_w / (float)sw;
    float sy = (float)dst_h / (float)sh;
    float s = (sx > sy) ? sx : sy;
    if (s <= 0.0f) {
        return NULL;
    }
    float crop_w = (float)dst_w / s;
    float crop_h = (float)dst_h / s;
    if (crop_w < 1.0f) crop_w = 1.0f;
    if (crop_h < 1.0f) crop_h = 1.0f;
    float x0 = ((float)sw - crop_w) * 0.5f;
    float y0 = ((float)sh - crop_h) * 0.5f;
    if (x0 < 0.0f) x0 = 0.0f;
    if (y0 < 0.0f) y0 = 0.0f;

    uint8_t *dst = scale_bilinear_region(src, sw, sh, dst_w, dst_h, x0, y0, crop_w, crop_h);
    if (dst) {
        if (ow) *ow = dst_w;
        if (oh) *oh = dst_h;
    }
    return dst;
}

static void blur_horizontal(const uint8_t *src, uint8_t *dst, int w, int h, int r)
{
    int win = 2 * r + 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * w * 2;
        int sr = 0, sg = 0, sb = 0;
        for (int k = -r; k <= r; k++) {
            int xx = k;
            if (xx < 0) xx = 0;
            if (xx >= w) xx = w - 1;
            int cr, cg, cb;
            rgb565_unpack(rgb565_load(row + (size_t)xx * 2), &cr, &cg, &cb);
            sr += cr;
            sg += cg;
            sb += cb;
        }
        for (int x = 0; x < w; x++) {
            uint16_t out = rgb565_pack((sr + win / 2) / win,
                                       (sg + win / 2) / win,
                                       (sb + win / 2) / win);
            rgb565_store(dst + ((size_t)y * w + x) * 2, out);

            int xa = x + r + 1;
            if (xa < 0) xa = 0;
            if (xa >= w) xa = w - 1;
            int xs = x - r;
            if (xs < 0) xs = 0;
            if (xs >= w) xs = w - 1;
            int ar, ag, ab, sr2, sg2, sb2;
            rgb565_unpack(rgb565_load(row + (size_t)xa * 2), &ar, &ag, &ab);
            rgb565_unpack(rgb565_load(row + (size_t)xs * 2), &sr2, &sg2, &sb2);
            sr += ar - sr2;
            sg += ag - sg2;
            sb += ab - sb2;
        }
    }
}

static void blur_vertical(const uint8_t *src, uint8_t *dst, int w, int h, int r)
{
    int win = 2 * r + 1;
    for (int x = 0; x < w; x++) {
        int sr = 0, sg = 0, sb = 0;
        for (int k = -r; k <= r; k++) {
            int yy = k;
            if (yy < 0) yy = 0;
            if (yy >= h) yy = h - 1;
            int cr, cg, cb;
            rgb565_unpack(rgb565_load(src + ((size_t)yy * w + x) * 2), &cr, &cg, &cb);
            sr += cr;
            sg += cg;
            sb += cb;
        }
        for (int y = 0; y < h; y++) {
            uint16_t out = rgb565_pack((sr + win / 2) / win,
                                       (sg + win / 2) / win,
                                       (sb + win / 2) / win);
            rgb565_store(dst + ((size_t)y * w + x) * 2, out);

            int ya = y + r + 1;
            if (ya < 0) ya = 0;
            if (ya >= h) ya = h - 1;
            int ys = y - r;
            if (ys < 0) ys = 0;
            if (ys >= h) ys = h - 1;
            int ar, ag, ab, sr2, sg2, sb2;
            rgb565_unpack(rgb565_load(src + ((size_t)ya * w + x) * 2), &ar, &ag, &ab);
            rgb565_unpack(rgb565_load(src + ((size_t)ys * w + x) * 2), &sr2, &sg2, &sb2);
            sr += ar - sr2;
            sg += ag - sg2;
            sb += ab - sb2;
        }
    }
}

bool music_cover_blur_inplace(uint8_t *buf, uint32_t w, uint32_t h, uint32_t radius)
{
    if (!buf || w == 0 || h == 0 || radius == 0) {
        return true;
    }
    if (radius > 20) {
        radius = 20;
    }
    uint8_t *tmp = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        return false;
    }
    blur_horizontal(buf, tmp, (int)w, (int)h, (int)radius);
    blur_vertical(tmp, buf, (int)w, (int)h, (int)radius);
    heap_caps_free(tmp);
    return true;
}
