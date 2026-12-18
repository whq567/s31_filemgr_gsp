#include "perf_monitor.h"
#include "perf_rates.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "video_player.h"
#include "settings.h"
#include "music_player.h"
#include "music_bt.h"

LV_FONT_DECLARE(cjk_font_24);
static atomic_uint media_bytes, drops;
static portMUX_TYPE decode_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t decode_us, decodes;
static uint32_t ui_frames, dma_frames;
static lv_obj_t *panel, *hud, *pin_label, *lines[10];
static lv_timer_t *timer;

void perf_media_read(uint32_t bytes) { atomic_fetch_add_explicit(&media_bytes, bytes, memory_order_relaxed); }
void perf_drop(void) { atomic_fetch_add_explicit(&drops, 1, memory_order_relaxed); }
void perf_ui_frame(void) { ++ui_frames; }
void perf_dma_frame(void) { ++dma_frames; }
void perf_decode(uint32_t us)
{
    portENTER_CRITICAL(&decode_lock);
    decode_us += us;
    ++decodes;
    portEXIT_CRITICAL(&decode_lock);
}

typedef struct {
    uint32_t time, idle[2], bytes, ui, dma, dropped, decode, count;
} sample_t;
static sample_t previous;

static sample_t sample(void)
{
    sample_t s = { .time = (uint32_t)esp_timer_get_time(), .bytes = media_bytes,
                   .ui = ui_frames, .dma = dma_frames, .dropped = drops };
    portENTER_CRITICAL(&decode_lock);
    s.decode = decode_us;
    s.count = decodes;
    portEXIT_CRITICAL(&decode_lock);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER
    for (int i=0; i<CONFIG_FREERTOS_NUMBER_OF_CORES && i<2; ++i) {
        TaskStatus_t status = {0};
        vTaskGetInfo(xTaskGetIdleTaskHandleForCore(i), &status, pdFALSE, eInvalid);
        s.idle[i] = (uint32_t)status.ulRunTimeCounter;
    }
#endif
    return s;
}

static void refresh(lv_timer_t *t)
{
    (void)t;
    sample_t s = sample(), p = previous;
    previous = s;
    uint32_t dt = s.time - p.time;
    unsigned fps = perf_rate(s.ui-p.ui, dt, 10);
    unsigned skipped = s.dropped-p.dropped;
    float temp = video_chip_temperature();
    char degrees[18] = "--";
    if (temp > -100) snprintf(degrees, sizeof(degrees), "%d C", (int)(temp+0.5f));
    if (hud && !panel) {
        lv_label_set_text_fmt(hud, "%u.%u FPS   %s   -%u", fps/10, fps%10, degrees, skipped);
        return;
    }
    if (!panel) return;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER
    lv_label_set_text_fmt(lines[0], "CPU 0   %u%%       CPU 1   %u%%",
        perf_busy(s.idle[0]-p.idle[0],dt), perf_busy(s.idle[1]-p.idle[1],dt));
#else
    lv_label_set_text(lines[0], "CPU   --");
#endif
    lv_label_set_text_fmt(lines[1], "温度   %s     运行   %u min", degrees, (unsigned)(esp_timer_get_time()/60000000));
    for (int i=0; i<2; ++i) {
        uint32_t caps = MALLOC_CAP_8BIT | (i ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL);
        lv_label_set_text_fmt(lines[i+2], "%s  %u KB   最大块 %u KB", i ? "PSRAM" : "RAM",
            (unsigned)(heap_caps_get_free_size(caps)/1024), (unsigned)(heap_caps_get_largest_free_block(caps)/1024));
    }
    lv_label_set_text_fmt(lines[4], "媒体读取   %u KB/s", perf_rate(s.bytes-p.bytes, dt, 1)/1024);
    unsigned dma = perf_rate(s.dma-p.dma, dt, 10);
    lv_label_set_text_fmt(lines[5], "UI   %u.%u FPS    直送   %u.%u FPS", fps/10, fps%10, dma/10, dma%10);
    unsigned calls = s.count-p.count;
    if (calls) lv_label_set_text_fmt(lines[6], "解码   %u us/次    跳帧   %u", (unsigned)((s.decode-p.decode)/calls), skipped);
    else lv_label_set_text_fmt(lines[6], "解码   --    跳帧   %u", skipped);
    lv_label_set_text_fmt(lines[7], "蓝牙   %s    重试   %u", music_bt_state_str(), music_bt_retries());
    lv_label_set_text_fmt(lines[8], "音频缓冲   %u ms", (unsigned)((uint64_t)music_player_buffer_bytes()*1000/176400));
    wifi_ap_record_t ap;
    if (!settings_wifi_ready()) lv_label_set_text(lines[9], "Wi-Fi   已关闭");
    else if (esp_wifi_sta_get_ap_info(&ap)==ESP_OK)
        lv_label_set_text_fmt(lines[9], "Wi-Fi   %d dBm     CH %u", (int)ap.rssi, (unsigned)ap.primary);
    else lv_label_set_text(lines[9], "Wi-Fi   未连接");
}

static void dismiss(lv_event_t *e)
{
    (void)e;
    lv_obj_del(panel);
    panel = NULL;
    if (hud) lv_obj_clear_flag(hud, LV_OBJ_FLAG_HIDDEN);
    else { lv_timer_del(timer); timer = NULL; }
}

static void toggle_hud(lv_event_t *e)
{
    (void)e;
    if (hud) {
        lv_obj_del(hud);
        hud = NULL;
    } else {
        hud = lv_label_create(lv_layer_top());
        lv_obj_add_flag(hud, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(hud, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(hud, &cjk_font_24, 0);
        lv_obj_set_style_text_color(hud, lv_color_hex(0x89F6CD), 0);
        lv_obj_set_style_bg_color(hud, lv_color_hex(0x101824), 0);
        lv_obj_set_style_bg_opa(hud, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(hud, 8, 0);
        lv_label_set_text(hud, "FPS  --");
        lv_obj_align(hud, LV_ALIGN_TOP_MID, 0, 3);
    }
    lv_label_set_text(pin_label, hud ? "关闭悬浮条" : "开启悬浮条");
}

void perf_show(lv_event_t *e)
{
    (void)e;
    if (panel) return;
    if (hud) lv_obj_add_flag(hud, LV_OBJ_FLAG_HIDDEN);
    panel = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, 460, 460);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(panel, &cjk_font_24, 0);
    lv_obj_set_style_text_color(panel, lv_color_hex(0xE6EDF3), 0);
    lv_obj_t *title = lv_label_create(panel);
    lv_label_set_text(title, "性能监视器");
    lv_obj_set_pos(title, 20, 12);
    lv_obj_set_style_text_color(title, lv_color_hex(0x89F6CD), 0);
    for (int i=0; i<10; ++i) {
        lines[i] = lv_label_create(panel);
        lv_obj_set_size(lines[i], 428, 33);
        lv_label_set_long_mode(lines[i], LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(lines[i], 18, 55+33*i);
    }
    for (int i=0; i<2; ++i) {
        lv_obj_t *button = lv_btn_create(panel);
        lv_obj_set_size(button, 192, 48);
        lv_obj_set_pos(button, 26+216*i, 398);
        lv_obj_set_style_bg_color(button, lv_color_hex(i ? 0x284160 : 0x17685B), 0);
        lv_obj_t *text = lv_label_create(button);
        lv_obj_set_style_text_font(text, &cjk_font_24, 0);
        if (!i) pin_label = text;
        lv_label_set_text(text, i ? "返回" : hud ? "关闭悬浮条" : "开启悬浮条");
        lv_obj_center(text);
        lv_obj_add_event_cb(button, i ? dismiss : toggle_hud, LV_EVENT_CLICKED, NULL);
    }
    if (!timer) timer = lv_timer_create(refresh, 1000, NULL);
    previous = sample();
    refresh(NULL);
    lv_label_set_text(lines[0], "CPU   采样中...");
    lv_timer_reset(timer);
}
