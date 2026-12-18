/*
 * 蓝牙 A2DP Source（经典蓝牙音频输出）
 *
 * 复用 settings.c 的蓝牙协议栈初始化（controller + bluedroid + GAP + SPP），
 * 这里只负责 A2DP source 的注册、连接和媒体流控制。
 */

#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"

#include "music_bt.h"
#include "pet.h"
#include "pet_reply.h"
#include "music_player.h"
#include "settings.h"

static const char *TAG = "music_bt";

#define BT_EVT_CONNECT   0x1000
#define BT_EVT_DISCONNECT 0x1001
#define BT_EVT_HEARTBEAT 0x1002

typedef struct {
    uint16_t event;
    void *param;
} bt_msg_t;

static QueueHandle_t s_queue = NULL;
static TaskHandle_t s_task = NULL;
static TimerHandle_t s_timer = NULL;
/* 保留一个工作队列，切换电源只重建协议。关机前先让工作任务停止重连。 */
static atomic_bool s_inited;
static EventGroupHandle_t s_events;
static bool s_avrc, s_a2dp;
enum {
    QUIESCED = BIT0, LINK_DOWN = BIT1, AVRC_DOWN = BIT2, AUDIO_DOWN = BIT3,
    AUDIO_UP = BIT4, LINK_UP = BIT5, BT_EVT_QUIESCE = 0x1003
};

static atomic_int s_conn_state = 0;   /* 0=未连接 1=连接中 2=已连接 3=播放中 */
static esp_bd_addr_t s_bda;
static bool s_bda_valid = false;
static int64_t s_connect_ts = 0;
static int s_connect_retry = 0;
static bool s_want_conn = false;
static int64_t s_last_pcm_us, s_media_request_us;

static bool audio_pending(void)
{
    return pet_reply_playing() || (!music_player_is_paused() && music_player_buffer_bytes() > 0);
}

// Only the BT worker mutates the active link and the requested destination.
static esp_bd_addr_t s_target;
static bool s_closing;
static int64_t s_retry_at;

static bool post_event(uint16_t event, const void *param, size_t len)
{
    if (!s_queue || !s_inited) return false;
    bt_msg_t m = {.event = event};
    if (len && param) {
        m.param = malloc(len);
        if (!m.param) return false;
        memcpy(m.param, param, len);
    }
    if (xQueueSend(s_queue, &m, pdMS_TO_TICKS(10)) == pdTRUE) return true;
    free(m.param);
    ESP_LOGW(TAG, "BT queue full: %u", event);
    return false;
}

static int32_t a2d_data_cb(uint8_t *buf, int32_t len)
{
    if (len < 0) {
        return 0;   /* flush 请求 */
    }
    if (!s_inited || !buf || len == 0) {
        return 0;
    }
    int32_t pet = pet_audio_read(buf, len);
    return pet ? pet : music_player_read(buf, len);
}

static void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    if (event == ESP_A2D_PROF_STATE_EVT && param) {
        xEventGroupSetBits(s_events, param->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS ? AUDIO_UP : AUDIO_DOWN);
        return;
    }
    if (event == ESP_A2D_CONNECTION_STATE_EVT && param) {
        if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            xEventGroupClearBits(s_events, LINK_UP);
            xEventGroupSetBits(s_events, LINK_DOWN);
        } else {
            xEventGroupClearBits(s_events, LINK_DOWN);
            if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED)
                xEventGroupSetBits(s_events, LINK_UP);
        }
        ESP_LOGI(TAG, "a2d_cb conn state=%d", (int)param->conn_stat.state);
    } else if (event != ESP_A2D_CONNECTION_STATE_EVT) {
        ESP_LOGI(TAG, "a2d_cb event=%d", (int)event);
    }
    post_event((uint16_t)event, param, sizeof(esp_a2d_cb_param_t));
}

/* 远程设备会尝试连 AVRCP（PSM 23），必须初始化 AVRCP CT，否则会报 unknown PSM */
static void avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    if (event == ESP_AVRC_CT_PROF_STATE_EVT && param &&
        param->avrc_ct_init_stat.state == ESP_AVRC_DEINIT_SUCCESS)
        xEventGroupSetBits(s_events, AVRC_DOWN);
}

static bool selected_link(void)
{
    return s_bda_valid && !s_closing && s_want_conn && !memcmp(s_target, s_bda, 6);
}

static void retry_later(void)
{
    if (!s_want_conn || s_connect_retry >= 3) {
        if (s_want_conn) settings_bt_result(s_target, false);
        s_want_conn = false;
        s_conn_state = 0;
        return;
    }
    s_conn_state = 1;
    s_retry_at = esp_timer_get_time() + (1000000LL << s_connect_retry++);
}

static void start_target(void)
{
    if (!s_want_conn || s_bda_valid || settings_bt_scanning() || !s_inited) return;
    memcpy(s_bda, s_target, 6);
    s_connect_ts = esp_timer_get_time();
    s_conn_state = 1;
    esp_err_t result = esp_a2d_source_connect(s_bda);
    ESP_LOGI(TAG, "A2DP connect attempt %d: %s", s_connect_retry + 1, esp_err_to_name(result));
    s_bda_valid = result == ESP_OK;
    if (!s_bda_valid) retry_later();
}

static void close_link(void)
{
    if (!s_bda_valid || s_closing) return;
    s_closing = esp_a2d_source_disconnect(s_bda) == ESP_OK;
    s_connect_ts = esp_timer_get_time();
    if (!s_closing) ESP_LOGW(TAG, "A2DP disconnect request failed");
}

static void handle_event(uint16_t event, void *param)
{
    esp_a2d_cb_param_t *a2d = (esp_a2d_cb_param_t *)param;

    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT:
        if (!a2d) {
            break;
        }
        if (s_bda_valid && memcmp(s_bda, a2d->conn_stat.remote_bda, 6)) {
            if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED)
                esp_a2d_source_disconnect(a2d->conn_stat.remote_bda);
            break;
        }
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            if (!s_bda_valid) break;
            const bool switching = s_want_conn && memcmp(s_target, s_bda, 6);
            s_bda_valid = s_closing = false;
            if (switching) {
                s_retry_at = esp_timer_get_time() + 300000;
                s_conn_state = 1;
            } else retry_later();
            break;
        }
        if (!s_bda_valid) {
            memcpy(s_bda, a2d->conn_stat.remote_bda, 6);
            s_bda_valid = true;
            s_connect_ts = esp_timer_get_time();
            if (!s_want_conn) {
                memcpy(s_target, s_bda, 6);
                s_want_conn = true;
            }
        }
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
            // Bluedroid can ignore disconnect while OPENING. Close again once connected.
            s_closing = false;
            if (!selected_link()) {
                close_link();
                break;
            }
            s_conn_state = 2;
            s_connect_retry = 0;
            settings_bt_result(s_bda, true);
            s_media_request_us = 0;
            s_last_pcm_us = esp_timer_get_time();
        } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTING) {
            s_conn_state = 1;
        } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTING) {
            s_closing = true;
            s_connect_ts = esp_timer_get_time();
            s_conn_state = 1;
        }
        break;

    case ESP_A2D_AUDIO_STATE_EVT:
        if (!a2d || !selected_link() || memcmp(s_bda, a2d->audio_stat.remote_bda, 6)) {
            break;
        }
        if (a2d->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED) {
            ESP_LOGI(TAG, "A2DP 音频开始 (state=3)");
            s_conn_state = 3;
        } else if (a2d->audio_stat.state == ESP_A2D_AUDIO_STATE_SUSPEND) {
            ESP_LOGI(TAG, "A2DP 音频暂停 (state=2)");
            s_conn_state = 2;
        }
        break;

    case ESP_A2D_AUDIO_CFG_EVT:
        break;

    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        if (!a2d || !selected_link() || s_conn_state < 2) {
            break;
        }
        if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
            a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
            if (audio_pending()) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
        } else if (a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START &&
                   a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
            s_conn_state = 3;
            ESP_LOGI(TAG, "A2DP 媒体流已启动");
        }
        break;

    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT:
        if (a2d) {
            /* 不再主动 set_pref_mcc（部分耳机会拒绝 SBC 重配置并断开），
               让协议栈按 sink 能力自动协商默认 SBC 参数 */
            const esp_a2d_mcc_t *mcc = &a2d->a2d_report_snk_codec_caps_stat.mcc;
            ESP_LOGI(TAG, "sink codec type=%d", (int)mcc->type);
        }
        break;

    case BT_EVT_HEARTBEAT: {
        const int64_t now = esp_timer_get_time();
        if (s_bda_valid && (s_closing || s_conn_state < 2) && now - s_connect_ts > 18000000) {
            if (s_closing && !(xEventGroupGetBits(s_events) & LINK_UP)) {
                bool switching = s_want_conn && memcmp(s_target, s_bda, 6);
                s_bda_valid = s_closing = false;
                if (switching) start_target();
                else retry_later();
            } else {
                s_closing = false;
                close_link();
            }
        } else if (!s_bda_valid && s_want_conn && now >= s_retry_at) {
            start_target();
        } else if (s_conn_state >= 2 && selected_link() && !s_closing) {
            bool pending = audio_pending();
            if (pending) s_last_pcm_us = now;
            if (now - s_media_request_us >= 1200000) {
                if (pending && s_conn_state == 2) {
                    s_media_request_us = now;
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
                } else if (!pending && s_conn_state == 3 && now - s_last_pcm_us >= 2500000) {
                    // Keep the connection, but don't encode/transmit silence indefinitely.
                    s_media_request_us = now;
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
                }
            }
        }
        break;
    }

    case BT_EVT_CONNECT:
        if (!param) break;
        memcpy(s_target, param, 6);
        s_want_conn = true;
        s_connect_retry = 0;
        s_retry_at = 0;
        if (selected_link()) {
            if (s_conn_state >= 2) settings_bt_result(s_bda, true);
            break;
        }
        s_conn_state = 1;
        if (s_bda_valid) close_link();
        else start_target();
        break;

    case BT_EVT_DISCONNECT:
        s_want_conn = false;
        if (s_bda_valid) close_link();
        else s_conn_state = 0;
        break;

    default:
        break;
    }
}

static void music_bt_task(void *arg)
{
    (void)arg;
    bt_msg_t m;
    while (xQueueReceive(s_queue, &m, portMAX_DELAY) == pdTRUE) {
        if (m.event == BT_EVT_QUIESCE) {
            s_want_conn = false;
            s_connect_retry = 0;
            if (s_bda_valid && s_conn_state != 0) {
                /* Bluedroid 在 OPENING 阶段忽略断开请求。等在途连接结束后再断开。 */
                EventBits_t link = xEventGroupWaitBits(s_events, LINK_DOWN | LINK_UP,
                                                       pdFALSE, pdFALSE, pdMS_TO_TICKS(6000));
                if (link & LINK_UP) esp_a2d_source_disconnect(s_bda);
                if (!link) ESP_LOGW(TAG, "等待蓝牙连接结束超时");
            } else {
                xEventGroupSetBits(s_events, LINK_DOWN);
            }
            s_conn_state = 0;
            s_bda_valid = s_closing = false;
            xEventGroupSetBits(s_events, QUIESCED);
        } else if (s_inited) {
            handle_event(m.event, m.param);
        }
        if (m.param) {
            free(m.param);
        }
    }
}

static void heartbeat_cb(TimerHandle_t t)
{
    (void)t;
    post_event(BT_EVT_HEARTBEAT, NULL, 0);
}

static bool wait_event(EventBits_t bit, int ms)
{
    bool done = (xEventGroupWaitBits(s_events, bit, pdTRUE, pdTRUE, pdMS_TO_TICKS(ms)) & bit) != 0;
    if (!done) ESP_LOGW(TAG, "蓝牙状态等待超时 0x%x", (unsigned)bit);
    return done;
}

/* 仅由无线控制任务调用，不持有 LVGL 锁。 */
bool music_bt_init(void)
{
    if (s_inited) return true;
    if (!s_events) s_events = xEventGroupCreate();
    if (!s_queue) s_queue = xQueueCreate(10, sizeof(bt_msg_t));
    if (!s_queue || !s_events) return false;
    if (!s_task && xTaskCreate(music_bt_task, "music_bt", 4096, NULL, 8, &s_task) != pdPASS)
        return false;
    if (!s_timer) s_timer = xTimerCreate("music_hb", pdMS_TO_TICKS(100), pdTRUE, NULL, heartbeat_cb);
    if (!s_timer) return false;

    xEventGroupClearBits(s_events, QUIESCED | LINK_DOWN | LINK_UP | AVRC_DOWN | AUDIO_DOWN | AUDIO_UP);
    if (esp_avrc_ct_register_callback(avrc_ct_cb) != ESP_OK ||
        esp_avrc_ct_init() != ESP_OK) return false;
    s_avrc = true;
    if (esp_a2d_register_callback(a2d_cb) != ESP_OK ||
        esp_a2d_source_init() != ESP_OK) return false;
    s_a2dp = true;
    if (!wait_event(AUDIO_UP, 3000) || esp_a2d_source_register_data_callback(a2d_data_cb) != ESP_OK)
        return false;
    s_inited = true;
    xTimerStart(s_timer, portMAX_DELAY);
    ESP_LOGI(TAG, "蓝牙音频已初始化");
    return true;
}

void music_bt_shutdown(void)
{
    if (atomic_exchange(&s_inited, false)) {
        xTimerStop(s_timer, portMAX_DELAY);
        bt_msg_t fence = {.event = BT_EVT_QUIESCE};
        xQueueSend(s_queue, &fence, portMAX_DELAY);
        xEventGroupWaitBits(s_events, QUIESCED, pdTRUE, pdTRUE, portMAX_DELAY);
        if (xEventGroupGetBits(s_events) & LINK_UP) wait_event(LINK_DOWN, 3500);
    }
    if (s_avrc && esp_avrc_ct_deinit() == ESP_OK) wait_event(AVRC_DOWN, 1500);
    if (s_a2dp && esp_a2d_source_deinit() == ESP_OK) wait_event(AUDIO_DOWN, 2500);
    s_avrc = s_a2dp = false;
}

bool music_bt_connect(const uint8_t *bda)
{
    if (!bda) {
        return false;
    }
    if (!s_inited || !settings_bt_ready()) {
        return false;
    }
    return post_event(BT_EVT_CONNECT, bda, 6);
}

void music_bt_disconnect(void)
{
    post_event(BT_EVT_DISCONNECT, NULL, 0);
}

bool music_bt_connected(void)
{
    return s_inited && s_conn_state >= 2;
}

const char *music_bt_state_str(void)
{
    if (!settings_bt_ready()) return "已关闭";
    switch (s_conn_state) {
    case 0:
        return "未连接";
    case 1:
        return "连接中";
    case 2:
        return "已连接";
    case 3:
        return "播放中";
    default:
        return "?";
    }
}
