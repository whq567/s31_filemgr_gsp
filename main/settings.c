/*
 * 设置系统（下拉呼出）
 *
 * 交互：
 *   - 从屏幕顶部（<40px）向下滑动 >60px → 呼出快捷设置面板
 *   - 面板内：亮度 / 音量 / 系统设置 / Wi-Fi 和蓝牙开关
 *
 * 说明：
 *   - Wi-Fi 使用 STA 模式扫描 + 连接
 *   - 蓝牙使用经典蓝牙 (BR/EDR) 做设备发现和 A2DP 音频输出
 *   - 所有 LVGL 操作在 LVGL 上下文里执行；跨线程（Wi-Fi/BT 事件）会先加锁
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"

#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "sys_diag.h"
#include "app_router.h"
#include "books.h"
#include "sensor_ui.h"
#include "desk_clock.h"
#include "nvs.h"
#include "esp_check.h"
#include <stdatomic.h>

#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_spp_api.h"
#include "esp_bt_device.h"

#include "lvgl.h"
#include "settings.h"
#include "theme_ui.h"
#include "home.h"
#include "appcfg.h"
#include "music_ui.h"
#include "video_ui.h"
#include "filemgr.h"
#include "music_bt.h"
#include "music_player.h"

/* 蓝牙页查询接口，由 music_bt.c 提供。 */
extern bool music_bt_is_current(const uint8_t *addr);
extern bool music_bt_connecting(void);
extern unsigned music_bt_retries(void);

static const char *TAG = "settings";

#include "esp_heap_caps.h"
static void settings_log_mem(const char *tag)
{
    ESP_LOGI(TAG, "%s: internal=%uKB largest=%uKB psram=%.1fMB",
             tag,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / (1024.0 * 1024.0));
}

LV_FONT_DECLARE(cjk_font_24);

extern bool example_lvgl_lock(int timeout_ms);
extern void example_lvgl_unlock(void);
extern void app_set_brightness(int percent);
extern int app_get_brightness(void);

/* 颜色 */
#define C_PANEL   lv_color_hex(0x141a22)
#define C_TEXT    lv_color_hex(0xe6edf3)
#define C_MUTED   lv_color_hex(0x8b949e)
#define C_ACCENT  lv_color_hex(0x2f81f7)
#define C_BTN     lv_color_hex(0x21262d)
#define C_GREEN   lv_color_hex(0x238636)
#define C_RED     lv_color_hex(0xb62324)

/* 状态 */
static lv_obj_t *s_quick = NULL;
static lv_obj_t *s_system = NULL;
static lv_obj_t *s_wifi_page = NULL;
static lv_obj_t *s_bt_page = NULL;
static lv_obj_t *s_wifi_list = NULL;
static lv_obj_t *s_wifi_stat_lbl = NULL;
static lv_obj_t *s_bt_list = NULL;
static lv_obj_t *s_bt_stat_lbl = NULL;
static lv_obj_t *s_bright_lbl = NULL;
static lv_obj_t *s_vol_lbl = NULL;
static lv_obj_t *s_input = NULL;
static lv_obj_t *s_input_ta = NULL;
static void (*s_input_cb)(const char *) = NULL;

/* ---------------- 通用 UI 工具 ---------------- */
static void set_cjk(lv_obj_t *o)
{
    if (!o) {
        return;
    }
    lv_obj_set_style_text_font(o, &cjk_font_24, 0);
    uint32_t n = lv_obj_get_child_cnt(o);
    for (uint32_t i = 0; i < n; i++) {
        set_cjk(lv_obj_get_child(o, i));
    }
}

static lv_obj_t *mk_btn(lv_obj_t *parent, const char *txt, int w, int h, lv_color_t color)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, color, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    return b;
}

/* 所有开关请求交给同一任务，避免同时初始化 Wi-Fi 和蓝牙。
 * LVGL 独占按钮指针及 busy。任务通过原子变量返回驱动状态和完成消息。 */
enum { RADIO_WIFI, RADIO_BT, RADIO_COUNT };
typedef struct {
    const char *key;
    atomic_bool on, done;
    bool busy, target, remember, failed, save_failed;
    lv_obj_t *quick, *power, *scan;
} radio_t;
static radio_t s_radio[RADIO_COUNT] = {
    [RADIO_WIFI] = {.key = "wifi"},
    [RADIO_BT] = {.key = "bt"},
};
static TaskHandle_t s_radio_task;
static atomic_bool s_scan_done;
static atomic_bool s_scanning;
static void radio_refresh(int id);
static void radio_click(lv_event_t *e);
static void radio_enable_button(lv_obj_t *button, bool enable);

static void radio_add_button(int id, lv_obj_t *page, lv_obj_t *scan)
{
    radio_t *r = &s_radio[id];
    r->scan = scan;
    r->power = mk_btn(page, "", 134, 42, C_BTN);
    lv_obj_align(r->power, LV_ALIGN_TOP_RIGHT, -104, 0);
    lv_obj_add_event_cb(r->power, radio_click, LV_EVENT_CLICKED, (void *)(intptr_t)id);
    radio_refresh(id);
}

static void overlay_close(void)
{
    if (s_quick) {
        sensor_quick_bind(NULL);
        lv_obj_del(s_quick);
        s_quick = NULL;
        s_radio[RADIO_WIFI].quick = s_radio[RADIO_BT].quick = NULL;
        s_vol_lbl = NULL;
        s_bright_lbl = NULL;
    }
}

static void backdrop_cb(lv_event_t *e)
{
    (void)e;
    overlay_close();
}

/* ---------------- 输入对话框（键盘） ---------------- */
static void input_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        const char *txt = lv_textarea_get_text(s_input_ta);
        char *copy = strdup(txt ? txt : "");
        void (*cb)(const char *) = s_input_cb;
        if (s_input) {
            lv_obj_del(s_input);
            s_input = NULL;
            s_input_ta = NULL;
        }
        if (cb) {
            cb(copy);
        }
        free(copy);
    } else if (code == LV_EVENT_CANCEL) {
        if (s_input) {
            lv_obj_del(s_input);
            s_input = NULL;
            s_input_ta = NULL;
        }
    }
}

static void input_btn_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    const char *txt = lv_label_get_text(lv_obj_get_child(b, 0));
    if (strcmp(txt, "确定") == 0) {
        const char *t = lv_textarea_get_text(s_input_ta);
        char *copy = strdup(t ? t : "");
        void (*cb)(const char *) = s_input_cb;
        if (s_input) {
            lv_obj_del(s_input);
            s_input = NULL;
            s_input_ta = NULL;
        }
        if (cb) {
            cb(copy);
        }
        free(copy);
    } else {
        if (s_input) {
            lv_obj_del(s_input);
            s_input = NULL;
            s_input_ta = NULL;
        }
    }
}

static void settings_input(const char *title, const char *initial, void (*cb)(const char *))
{
    s_input_cb = cb;
    s_input = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_input, 460, 460);
    lv_obj_set_pos(s_input, 0, 0);
    lv_obj_set_style_bg_color(s_input, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(s_input, 0, 0);
    lv_obj_set_style_radius(s_input, 0, 0);
    lv_obj_set_style_pad_all(s_input, 6, 0);

    lv_obj_t *t = lv_label_create(s_input);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, C_ACCENT, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 4, 0);

    s_input_ta = lv_textarea_create(s_input);
    lv_obj_set_size(s_input_ta, 440, 56);
    lv_obj_align(s_input_ta, LV_ALIGN_TOP_MID, 0, 36);
    lv_textarea_set_one_line(s_input_ta, true);
    lv_textarea_set_text(s_input_ta, initial ? initial : "");

    lv_obj_t *ok = mk_btn(s_input, "确定", 120, 50, C_GREEN);
    lv_obj_align(ok, LV_ALIGN_TOP_LEFT, 10, 104);
    lv_obj_add_event_cb(ok, input_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cancel = mk_btn(s_input, "取消", 120, 50, C_BTN);
    lv_obj_align(cancel, LV_ALIGN_TOP_RIGHT, -10, 104);
    lv_obj_add_event_cb(cancel, input_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *kb = lv_keyboard_create(s_input);
    lv_obj_set_size(kb, 456, 290);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_input_ta);
    lv_obj_add_event_cb(kb, input_kb_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, input_kb_cb, LV_EVENT_CANCEL, NULL);

    set_cjk(s_input);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_16, 0);
}


/* ================= TF 卡配置持久化 ================= */
#define CFG_DIR    "/sdcard/config"
#define WIFI_CFG   CFG_DIR "/wifi.txt"
#define BT_CFG     CFG_DIR "/bt.txt"

static char s_saved_ssid[33];
static char s_saved_pass[65];
static char s_saved_bt_addr[20];
static char s_saved_bt_name[64];
static bool s_have_wifi_cfg = false;
static bool s_have_bt_cfg = false;


static void cfg_trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = 0;
    }
}

static void bdaddr_str(char *out, size_t len, const esp_bd_addr_t bda)
{
    snprintf(out, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
}

static void cfg_save_wifi(const char *ssid, const char *pass)
{
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(WIFI_CFG, "w");
    if (!f) {
        ESP_LOGW(TAG, "无法写 %s", WIFI_CFG);
        return;
    }
    fprintf(f, "ssid=%s\npass=%s\n", ssid, pass ? pass : "");
    fclose(f);
    ESP_LOGI(TAG, "Wi-Fi 配置已保存: %s", WIFI_CFG);
}

static void cfg_save_bt(const char *addr, const char *name)
{
    mkdir(CFG_DIR, 0777);
    FILE *f = fopen(BT_CFG, "w");
    if (!f) {
        ESP_LOGW(TAG, "无法写 %s", BT_CFG);
        return;
    }
    fprintf(f, "addr=%s\nname=%s\n", addr, name ? name : "");
    fclose(f);
    ESP_LOGI(TAG, "蓝牙配置已保存: %s (%s)", addr, name ? name : "");
}

static void cfg_load(void)
{
    s_have_wifi_cfg = false;
    s_have_bt_cfg = false;
    s_saved_ssid[0] = 0;
    s_saved_pass[0] = 0;
    s_saved_bt_addr[0] = 0;
    s_saved_bt_name[0] = 0;

    FILE *f = fopen(WIFI_CFG, "r");
    if (f) {
        char line[192];
        while (fgets(line, sizeof(line), f)) {
            cfg_trim(line);
            if (strncmp(line, "ssid=", 5) == 0) {
                snprintf(s_saved_ssid, sizeof(s_saved_ssid), "%.32s", line + 5);
            } else if (strncmp(line, "pass=", 5) == 0) {
                snprintf(s_saved_pass, sizeof(s_saved_pass), "%.64s", line + 5);
            }
        }
        fclose(f);
        s_have_wifi_cfg = (s_saved_ssid[0] != 0);
    }

    f = fopen(BT_CFG, "r");
    if (f) {
        char line[192];
        while (fgets(line, sizeof(line), f)) {
            cfg_trim(line);
            if (strncmp(line, "addr=", 5) == 0) {
                snprintf(s_saved_bt_addr, sizeof(s_saved_bt_addr), "%.19s", line + 5);
            } else if (strncmp(line, "name=", 5) == 0) {
                snprintf(s_saved_bt_name, sizeof(s_saved_bt_name), "%.63s", line + 5);
            }
        }
        fclose(f);
        s_have_bt_cfg = (s_saved_bt_addr[0] != 0);
    }

    ESP_LOGI(TAG, "配置载入: wifi=%s bt=%s",
             s_have_wifi_cfg ? s_saved_ssid : "无",
             s_have_bt_cfg ? s_saved_bt_addr : "无");
}

/* ================= Wi-Fi ================= */
#define MAX_AP   20
static wifi_ap_record_t s_aps[MAX_AP];
static int s_ap_cnt = 0;
static bool s_wifi_inited = false;
static bool s_wifi_events_ready;
static atomic_bool s_sta_stopped;
static atomic_bool s_wifi_online, s_wifi_joining;
static atomic_uint s_wifi_retry_at, s_wifi_attempt;
#define WIFI_RETRY_BIT (1U << RADIO_COUNT)
#define WIFI_RF_RESET_BIT (1U << (RADIO_COUNT + 1))
#include "rf_policy.h"

// Owned by radio_worker. Driver TX limits are in quarter dBm.
static rf_policy_t s_rf_policy;
static int8_t s_rf_original;
static int8_t s_rf_applied;
static bool s_rf_active;

static void wifi_rf_update(int rssi)
{
    unsigned old_level = s_rf_policy.level;
    rf_policy_t next = s_rf_policy;
    unsigned level = rf_policy_step(&next, rssi);
    if (level == old_level) {
        s_rf_policy = next;
        return;
    }

    int8_t before, after;
    if (esp_wifi_get_max_tx_power(&before) != ESP_OK) return;

    bool was_active = s_rf_active;
    int original = was_active ? s_rf_original : before;
    // Respect an external change to the driver's power limit.
    if (was_active && before != s_rf_applied) {
        s_rf_policy.level = RF_POLICY_FULL;
        s_rf_policy.previous_strong = false;
        s_rf_active = false;
        s_rf_original = 0;
        s_rf_applied = 0;
        return;
    }

    int8_t target = (int8_t)rf_policy_cap(level, original);
    int8_t applied = before;
    if (target != before) {
        esp_err_t err = esp_wifi_set_max_tx_power(target);
        if (err != ESP_OK) {
            ESP_LOGW(TAG,"RF power change failed: %s",esp_err_to_name(err));
            return;
        }
        if (esp_wifi_get_max_tx_power(&after) == ESP_OK) {
            ESP_LOGI(TAG,"RF power RSSI=%d cap %d -> %d quarter-dBm",rssi,before,after);
            applied = after;
        } else {
            applied = target;
        }
    }

    if (!was_active) {
        s_rf_original = before;
        s_rf_active = true;
    }
    s_rf_applied = applied;
    s_rf_policy = next;
    if (level == RF_POLICY_FULL) {
        s_rf_active = false;
        s_rf_original = 0;
        s_rf_applied = 0;
    }
}

static uint32_t wifi_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }

static void wifi_retry_later(void)
{
    static const unsigned delays[]={2,5,10,20,45,60};
    unsigned i=atomic_load(&s_wifi_attempt);
    if (i<5) atomic_store(&s_wifi_attempt,i+1);
    unsigned at=wifi_ms()+delays[i]*1000;
    atomic_store(&s_wifi_retry_at,at?at:1);
    ESP_LOGI(TAG,"STA retry in %u s",delays[i]);
}

static void wifi_join(void)
{
    s_wifi_retry_at=0;
    s_wifi_joining=true;
    esp_err_t err=esp_wifi_connect();
    ESP_LOGI(TAG,"STA join: %s",esp_err_to_name(err));
    if (err!=ESP_OK) {
        s_wifi_joining=false;
        wifi_retry_later();
    }
}

static void wifi_set_status(const char *txt)
{
    if (example_lvgl_lock(50)) {
        if (s_wifi_stat_lbl && settings_wifi_ready() && !s_radio[RADIO_WIFI].busy)
            lv_label_set_text(s_wifi_stat_lbl, txt);
        example_lvgl_unlock();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        atomic_store(&s_sta_stopped, true);
        return;
    }
    if (!settings_wifi_ready()) return;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_SCAN_DONE) {
            s_scan_done = true;
            return;
        }
        if (id == WIFI_EVENT_STA_CONNECTED) {
            s_wifi_retry_at=0;
            wifi_set_status("已连接，等待 IP");
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_wifi_online=s_wifi_joining=false;
            xTaskNotify(s_radio_task,WIFI_RF_RESET_BIT,eSetBits);
            unsigned reason=((wifi_event_sta_disconnected_t *)data)->reason;
            ESP_LOGW(TAG,"STA down reason=%u",reason);
            if (reason==WIFI_REASON_AUTH_FAIL && s_wifi_attempt>=2) {
                s_wifi_retry_at=0;
                wifi_set_status("认证失败，请检查密码");
            } else {
                wifi_retry_later();
                wifi_set_status("未连接，等待重试");
            }
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) {
            s_wifi_online=true;
            s_wifi_joining=false;
            s_wifi_retry_at=s_wifi_attempt=0;
            ESP_LOGI(TAG,"STA got IP");
            desk_clock_network_ready();
            wifi_set_status("已连接（已获取 IP）");
            wifi_config_t wc = {0};
            if (esp_wifi_get_config(WIFI_IF_STA, &wc) == ESP_OK && wc.sta.ssid[0]) {
                if (s_have_wifi_cfg && !strncmp(s_saved_ssid,(char *)wc.sta.ssid,32) &&
                    !strncmp(s_saved_pass,(char *)wc.sta.password,64)) return;
                snprintf(s_saved_ssid, sizeof(s_saved_ssid), "%.32s", (char *)wc.sta.ssid);
                snprintf(s_saved_pass, sizeof(s_saved_pass), "%.64s", (char *)wc.sta.password);
                s_have_wifi_cfg = true;
                cfg_save_wifi(s_saved_ssid, s_saved_pass);
            }
        }
    }
}

static esp_err_t wifi_power(bool on)
{
    static esp_netif_t *sta;
    if (!on) {
        s_radio[RADIO_WIFI].on = false;
        s_wifi_online=s_wifi_joining=false;
        s_wifi_retry_at=s_wifi_attempt=0;
        atomic_store(&s_sta_stopped, false);
        esp_wifi_scan_stop();
        wifi_rf_update(0);
        // esp_wifi_stop disconnects the station. Avoid queueing a second disconnect.
        esp_err_t err = esp_wifi_stop();
        s_scan_done = false;
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED && err != ESP_ERR_WIFI_NOT_INIT) {
            s_radio[RADIO_WIFI].on = true;
            return err;
        }
        // Keep the STA netif and event handlers, release driver buffers and task.
        if (!s_wifi_inited) return ESP_OK;
        // Wait for the station's default netif stop handler before driver teardown.
        if (err == ESP_OK) {
            for (int i = 0; i < 50 && !atomic_load(&s_sta_stopped); ++i)
                vTaskDelay(pdMS_TO_TICKS(10));
            if (!atomic_load(&s_sta_stopped)) {
                ESP_LOGW(TAG, "STA stop event pending, retaining stopped driver");
                return ESP_OK;
            }
        }
        err = esp_wifi_deinit();
        if (err == ESP_OK || err == ESP_ERR_WIFI_NOT_INIT) {
            s_wifi_inited = false;
            return ESP_OK;
        }
        return err;
    }

    if (!sta) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
        sta = esp_netif_create_default_wifi_sta();
        if (!sta) return ESP_ERR_NO_MEM;
    }
    if (!s_wifi_inited) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
        s_wifi_inited = true;
    }
    if (!s_wifi_events_ready) {
        ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL), TAG, "Wi-Fi events");
        ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL), TAG, "IP events");
        s_wifi_events_ready = true;
    }
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "wifi mode");
    s_wifi_retry_at=s_wifi_attempt=0;
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    wifi_rf_update(0);
    s_radio[RADIO_WIFI].on = true;
    if (s_have_wifi_cfg) {
        wifi_config_t wc = {0};
        memcpy(wc.sta.ssid, s_saved_ssid, sizeof(wc.sta.ssid));
        memcpy(wc.sta.password, s_saved_pass, sizeof(wc.sta.password));
        if (esp_wifi_set_config(WIFI_IF_STA, &wc) == ESP_OK) wifi_join();
        else ESP_LOGW(TAG, "Wi-Fi 自动连接配置失败");
    }
    return ESP_OK;
}

static void wifi_connect_cb(const char *password)
{
    if (!s_wifi_list || !settings_wifi_ready() || s_radio[RADIO_WIFI].busy) {
        return;
    }
    /* 用当前选中的 AP */
    int idx = (int)(intptr_t)lv_obj_get_user_data(s_wifi_list);
    if (idx < 0 || idx >= s_ap_cnt) {
        return;
    }
    wifi_config_t wc = {0};
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%s", (char *)s_aps[idx].ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%s", password);
    s_wifi_retry_at=s_wifi_attempt=0;
    if (esp_wifi_set_config(WIFI_IF_STA, &wc)!=ESP_OK) {
        lv_label_set_text(s_wifi_stat_lbl,"网络忙，请重试");
        return;
    }
    wifi_join();
    lv_label_set_text(s_wifi_stat_lbl, s_wifi_joining?"连接中...":"等待重试");
}

static void wifi_row_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(b);
    if (idx < 0 || idx >= s_ap_cnt) {
        return;
    }
    lv_obj_set_user_data(s_wifi_list, (void *)(intptr_t)idx);
    char title[80];
    snprintf(title, sizeof(title), "连接 %s", (char *)s_aps[idx].ssid);
    settings_input(title, "", wifi_connect_cb);
}

static void wifi_scan_and_show(void)
{
    radio_t *r = &s_radio[RADIO_WIFI];
    if (!s_wifi_list || !r->on || r->busy || s_scanning) return;
    if (s_wifi_joining) {
        lv_label_set_text(s_wifi_stat_lbl,"正在连接，稍后再扫描");
        return;
    }
    lv_obj_clean(s_wifi_list);
    s_ap_cnt = 0;
    s_scan_done = false;
    s_scanning = esp_wifi_scan_start(NULL, false) == ESP_OK;
    if (s_scanning) lv_obj_add_state(r->scan, LV_STATE_DISABLED);
    lv_label_set_text(s_wifi_stat_lbl, s_scanning ? "扫描中..." : "请稍后再扫描");
}

static void wifi_scan_finish(void)
{
    radio_t *r = &s_radio[RADIO_WIFI];
    if (!s_scanning || r->busy || !r->on) return;
    s_scanning = false;
    uint16_t n = MAX_AP;
    esp_err_t err = esp_wifi_scan_get_ap_records(&n, s_aps);
    ESP_LOGI(TAG, "Wi-Fi scan %s count=%u", esp_err_to_name(err), err == ESP_OK ? (unsigned)n : 0U);
    if (!s_wifi_list) return;
    lv_obj_clear_state(r->scan, LV_STATE_DISABLED);
    if (err != ESP_OK) {
        lv_label_set_text(s_wifi_stat_lbl, "扫描失败");
        return;
    }
    s_ap_cnt = n;
    for (int i = 0; i < s_ap_cnt; i++) {
        char txt[128];
        snprintf(txt, sizeof(txt), "%s    %d dBm%s",
                 (char *)s_aps[i].ssid, s_aps[i].rssi,
                 (s_aps[i].authmode == WIFI_AUTH_OPEN) ? "" : "（加密）");
        lv_obj_t *b = mk_btn(s_wifi_list, txt, 440, 56, C_BTN);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, wifi_row_cb, LV_EVENT_CLICKED, NULL);
    }
    char st[64];
    snprintf(st, sizeof(st), "%s找到 %d 个网络", s_wifi_online?"已连接  ":"", s_ap_cnt);
    lv_label_set_text(s_wifi_stat_lbl, st);
    set_cjk(s_wifi_list);
}

static void wifi_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_wifi_page) {
        lv_obj_del(s_wifi_page);
        s_wifi_page = NULL;
        s_wifi_list = NULL;
        s_wifi_stat_lbl = NULL;
        s_radio[RADIO_WIFI].scan = s_radio[RADIO_WIFI].power = NULL;
    }
}

static void wifi_scan_cb(lv_event_t *e)
{
    (void)e;
    wifi_scan_and_show();
}

static void wifi_page_show(void)
{
    overlay_close();
    if (s_wifi_page) return;
    s_wifi_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_wifi_page, 460, 460);
    lv_obj_set_pos(s_wifi_page, 0, 0);
    lv_obj_set_style_bg_color(s_wifi_page, C_PANEL, 0);
    lv_obj_set_style_border_width(s_wifi_page, 0, 0);
    lv_obj_set_style_radius(s_wifi_page, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_page, 4, 0);
    lv_obj_clear_flag(s_wifi_page, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_wifi_page);
    lv_label_set_text(title, "无线网络");
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 8, 4);

    lv_obj_t *close = mk_btn(s_wifi_page, "返回", 90, 44, C_BTN);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(close, wifi_close_cb, LV_EVENT_CLICKED, NULL);

    s_wifi_stat_lbl = lv_label_create(s_wifi_page);
    lv_label_set_text(s_wifi_stat_lbl, "正在初始化...");
    lv_obj_set_style_text_color(s_wifi_stat_lbl, C_MUTED, 0);
    lv_obj_align(s_wifi_stat_lbl, LV_ALIGN_TOP_LEFT, 8, 46);

    lv_obj_t *scan = mk_btn(s_wifi_page, "扫描", 90, 44, C_ACCENT);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, 0, 44);
    lv_obj_add_event_cb(scan, wifi_scan_cb, LV_EVENT_CLICKED, NULL);

    s_wifi_list = lv_obj_create(s_wifi_page);
    lv_obj_set_size(s_wifi_list, 452, 370);
    lv_obj_align(s_wifi_list, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_set_style_bg_color(s_wifi_list, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(s_wifi_list, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_list, 4, 0);
    lv_obj_set_flex_flow(s_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_wifi_list, 6, 0);

    radio_add_button(RADIO_WIFI, s_wifi_page, scan);
    set_cjk(s_wifi_page);
}

/* ================= 蓝牙 ================= */
#define MAX_BT_DEV          16
#define BT_SCAN_TIMEOUT_MS  15000U
static char s_bt_names[MAX_BT_DEV][64];
static char s_bt_macs[MAX_BT_DEV][20];
static esp_bd_addr_t s_bt_addrs[MAX_BT_DEV];
static int s_bt_cnt = 0;
static lv_obj_t *s_bt_row_lbl[MAX_BT_DEV];
static lv_obj_t *s_bt_row_mark[MAX_BT_DEV];
static lv_obj_t *s_bt_disc_btn = NULL;
static SemaphoreHandle_t s_spp_down;
static bool s_bt_pick_audio = false;
static bool s_spp_inited = false;
static esp_bd_addr_t s_spp_target;
static uint32_t s_spp_handle = 0;
static atomic_bool s_bt_searching;
static esp_bd_addr_t s_selected_audio;
static char s_selected_name[64];
static bool s_selecting;
// A switch is serialized with the radio power commands. Only the LVGL
// task changes the selected address, and it is frozen while busy.
static bool s_bt_switching;
static bool s_bt_outbound_only;
static bool s_bt_dialed;
static portMUX_TYPE s_result_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_bd_addr_t s_result_address;
static int s_result;
static uint32_t s_bt_scan_deadline;
static bool s_bt_scan_timed_out;
static bool s_bt_scan_canceled;
static bool s_bt_pending_connect;
static esp_bd_addr_t s_bt_pending_addr;
static char s_bt_pending_name[64];
static bool s_bt_retry_status;
static int s_bt_retry_shown = -1;
static bool s_bt_disconnecting;
static uint32_t s_bt_disconnect_deadline;
static bool s_bt_was_connected;
static bool s_bt_was_connecting;

static void bt_sync_controls(void);
static bool bt_connect_start(const uint8_t *addr, const char *name);

bool settings_bt_scanning(void)
{
    return s_bt_searching;
}

void settings_bt_result(const uint8_t *address, bool success)
{
    portENTER_CRITICAL(&s_result_lock);
    memcpy(s_result_address, address, 6);
    s_result = success ? 1 : -1;
    portEXIT_CRITICAL(&s_result_lock);
}

static void bt_set_status(const char *txt)
{
    if (example_lvgl_lock(50)) {
        if (s_bt_stat_lbl && settings_bt_ready() && !s_radio[RADIO_BT].busy) {
            lv_label_set_text(s_bt_stat_lbl, txt);
            s_bt_retry_status = false;
            s_bt_retry_shown = -1;
        }
        example_lvgl_unlock();
    }
}


static void bt_close_cb(lv_event_t *e);

static void bt_copy_name(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (!dst || cap == 0) return;
    if (src) {
        while (src[n] && src[n] != '\r' && src[n] != '\n' && n + 1 < cap) {
            dst[n] = src[n];
            n++;
        }
    }
    dst[n] = 0;
}

/* 点击设备后发起 A2DP 连接；搜索中先停搜索，等停止事件后再连，避免冲突。 */
static bool bt_connect_start(const uint8_t *addr, const char *name)
{
    if (!addr || !settings_bt_ready() || s_radio[RADIO_BT].busy) return false;
    bool rebuild = s_bt_dialed || s_have_bt_cfg || music_bt_connected() ||
                   music_bt_connecting() || music_bt_waiting();
    portENTER_CRITICAL(&s_result_lock);
    s_result = 0;
    portEXIT_CRITICAL(&s_result_lock);
    if (!rebuild && !music_bt_connect(addr)) {
        s_bt_retry_status = false;
        s_bt_retry_shown = -1;
        if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "连接请求失败，请重试");
        bt_sync_controls();
        return false;
    }
    memcpy(s_selected_audio, addr, 6);
    bt_copy_name(s_selected_name, sizeof(s_selected_name), name);
    s_selecting = true;
    s_bt_dialed = true;
    s_bt_disconnecting = false;
    s_bt_retry_status = true;
    s_bt_retry_shown = -1;
    if (rebuild) {
        radio_t *r=&s_radio[RADIO_BT];
        r->busy=true;
        r->target=true;
        r->remember=false;
        s_bt_switching=true;
        radio_refresh(RADIO_BT);
        xTaskNotify(s_radio_task,1U<<RADIO_BT,eSetBits);
    } else if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "连接中（蓝牙音频）...");
    bt_sync_controls();
    return true;
}

static void bt_dev_click_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(b);
    if (idx < 0 || idx >= s_bt_cnt || !settings_bt_ready() || s_radio[RADIO_BT].busy) {
        return;
    }
    if (music_bt_is_current(s_bt_addrs[idx]) &&
        (music_bt_connected() || music_bt_connecting())) {
        lv_label_set_text(s_bt_stat_lbl,
                          music_bt_connected() ? "当前已是该设备" : "正在连接该设备");
        return;
    }
    if (s_bt_searching) {
        s_bt_scan_canceled = true;
        if (esp_bt_gap_cancel_discovery() != ESP_OK) s_bt_searching = false;
        s_bt_pending_connect = true;
        memcpy(s_bt_pending_addr, s_bt_addrs[idx], 6);
        bt_copy_name(s_bt_pending_name, sizeof(s_bt_pending_name), s_bt_names[idx]);
        s_bt_retry_status = false;
        s_bt_retry_shown = -1;
        s_bt_disconnecting = false;
        lv_label_set_text(s_bt_stat_lbl, "正在停止搜索，随后切换...");
        bt_sync_controls();
        return;
    }
    s_bt_pending_connect = false;
    bt_connect_start(s_bt_addrs[idx], s_bt_names[idx]);
}

static void finish_audio_selection(void)
{
    esp_bd_addr_t address;
    portENTER_CRITICAL(&s_result_lock);
    int result = s_result;
    memcpy(address, s_result_address, 6);
    s_result = 0;
    portEXIT_CRITICAL(&s_result_lock);
    if (!result || !s_selecting || memcmp(address, s_selected_audio, 6)) return;
    s_selecting = false;
    s_bt_retry_status = false;
    s_bt_retry_shown = -1;
    if (!settings_bt_ready() || s_radio[RADIO_BT].busy) return;
    if (result > 0) {
        bdaddr_str(s_saved_bt_addr, sizeof(s_saved_bt_addr), address);
        snprintf(s_saved_bt_name, sizeof(s_saved_bt_name), "%s", s_selected_name);
        s_have_bt_cfg = true;
        cfg_save_bt(s_saved_bt_addr, s_saved_bt_name);
    }
    if (!s_bt_page) return;
    if (result > 0 && s_bt_pick_audio) bt_close_cb(NULL);
    else lv_label_set_text(s_bt_stat_lbl, result > 0 ? "蓝牙音频已连接" : "连接失败，请开启设备配对模式");
}

static void bt_spp_cb(esp_spp_cb_event_t event, esp_spp_cb_param_t *param)
{
    if (event == ESP_SPP_UNINIT_EVT) {
        xSemaphoreGive(s_spp_down);
        return;
    }
    if (!settings_bt_ready()) return;
    switch (event) {
    case ESP_SPP_INIT_EVT:
        break;
    case ESP_SPP_DISCOVERY_COMP_EVT:
        if (param->disc_comp.status == ESP_SPP_SUCCESS && param->disc_comp.scn_num > 0) {
            bt_set_status("发现服务，正在连接...");
            esp_spp_connect(ESP_SPP_SEC_AUTHENTICATE, ESP_SPP_ROLE_MASTER,
                            param->disc_comp.scn[0], s_spp_target);
        } else {
            bt_set_status("该设备不支持串口服务（SPP）");
        }
        break;
    case ESP_SPP_OPEN_EVT:
        if (param->open.status == ESP_SPP_SUCCESS) {
            s_spp_handle = param->open.handle;
            bt_set_status("已连接");
            char addr[20];
            bdaddr_str(addr, sizeof(addr), s_spp_target);
            const char *nm = s_saved_bt_name;
            for (int i = 0; i < s_bt_cnt; i++) {
                if (memcmp(s_bt_addrs[i], s_spp_target, 6) == 0) {
                    nm = s_bt_names[i];
                    break;
                }
            }
            snprintf(s_saved_bt_addr, sizeof(s_saved_bt_addr), "%s", addr);
            snprintf(s_saved_bt_name, sizeof(s_saved_bt_name), "%s", nm);
            s_have_bt_cfg = true;
            cfg_save_bt(s_saved_bt_addr, s_saved_bt_name);
        } else {
            bt_set_status("连接失败");
        }
        break;
    case ESP_SPP_CLOSE_EVT:
        s_spp_handle = 0;
        bt_set_status("已断开");
        break;
    default:
        break;
    }
}

static void bt_row_update_text(int idx)
{
    if (idx < 0 || idx >= s_bt_cnt || !s_bt_row_lbl[idx]) return;
    char txt[96];
    snprintf(txt, sizeof(txt), "%s\n%s", s_bt_names[idx], s_bt_macs[idx]);
    lv_label_set_text(s_bt_row_lbl[idx], txt);
}

static void bt_add_row(int idx)
{
    if (!s_bt_list || idx < 0 || idx >= s_bt_cnt) {
        return;
    }
    lv_obj_t *row = lv_btn_create(s_bt_list);
    lv_obj_set_size(row, 440, 64);
    lv_obj_set_style_bg_color(row, C_BTN, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_t *l = lv_label_create(row);
    s_bt_row_lbl[idx] = l;
    bt_row_update_text(idx);
    lv_obj_set_style_text_color(l, C_TEXT, 0);
    lv_obj_set_style_text_font(l, &cjk_font_24, 0);
    lv_obj_set_size(l, 310, 50);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_t *mark = lv_label_create(row);
    s_bt_row_mark[idx] = mark;
    lv_label_set_text(mark, "");
    lv_obj_set_style_text_color(mark, C_MUTED, 0);
    lv_obj_set_style_text_font(mark, &cjk_font_24, 0);
    lv_obj_align(mark, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_user_data(row, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(row, bt_dev_click_cb, LV_EVENT_CLICKED, NULL);
}

static int bt_find_addr(const uint8_t *addr)
{
    for (int i = 0; i < s_bt_cnt; i++) {
        if (memcmp(s_bt_addrs[i], addr, 6) == 0) return i;
    }
    return -1;
}

static bool bt_parse_addr(const char *txt, esp_bd_addr_t out)
{
    unsigned int b[6] = {0};
    if (!txt || sscanf(txt, "%x:%x:%x:%x:%x:%x",
                       &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

static bool bt_name_is_placeholder(const char *name)
{
    return !name || !name[0] || name[0] == '(';
}

/* 按地址去重；发现/扫描到的真实名称可补全已配对设备的占位名称。 */
static int bt_add_device(const char *name, const esp_bd_addr_t bda,
                         const char *fallback, bool *added)
{
    if (added) *added = false;
    int idx = bt_find_addr(bda);
    if (idx >= 0) {
        if (name && name[0] && !bt_name_is_placeholder(name) &&
            bt_name_is_placeholder(s_bt_names[idx])) {
            bt_copy_name(s_bt_names[idx], sizeof(s_bt_names[idx]), name);
            bt_row_update_text(idx);
        }
        return idx;
    }
    if (s_bt_cnt >= MAX_BT_DEV) return -1;

    idx = s_bt_cnt++;
    const char *show = (name && name[0]) ? name : (fallback ? fallback : "(未知设备)");
    bt_copy_name(s_bt_names[idx], sizeof(s_bt_names[idx]), show);
    snprintf(s_bt_macs[idx], sizeof(s_bt_macs[idx]), "%02X:%02X:%02X:%02X:%02X:%02X",
             bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    memcpy(s_bt_addrs[idx], bda, 6);
    bt_add_row(idx);
    if (added) *added = true;
    return idx;
}

static void bt_disc_add(const char *name, const esp_bd_addr_t bda)
{
    bool added = false;
    bt_add_device(name[0] ? name : NULL, bda, "(未知设备)", &added);
    if (added && s_bt_stat_lbl && !s_bt_disconnecting) {
        lv_label_set_text_fmt(s_bt_stat_lbl, "发现 %d 个设备", s_bt_cnt);
    }
}

/* 上次成功设备永远先加入列表，配对设备随后去重加入。 */
static void bt_add_saved_row(void)
{
    if (!s_saved_bt_addr[0]) return;
    esp_bd_addr_t bda;
    if (!bt_parse_addr(s_saved_bt_addr, bda)) return;
    bt_add_device(s_saved_bt_name[0] ? s_saved_bt_name : "(上次设备)",
                  bda, "(上次设备)", NULL);
}

static void bt_add_bonded_rows(void)
{
    if (!settings_bt_ready() || !s_bt_list) return;
    int num = esp_bt_gap_get_bond_device_num();
    if (num <= 0) return;
    if (num > MAX_BT_DEV) num = MAX_BT_DEV;

    esp_bd_addr_t list[MAX_BT_DEV];
    int count = num;
    if (esp_bt_gap_get_bond_device_list(&count, list) != ESP_OK) return;
    if (count > num) count = num;

    esp_bd_addr_t saved;
    bool have_saved = s_saved_bt_addr[0] && bt_parse_addr(s_saved_bt_addr, saved);
    for (int i = 0; i < count; i++) {
        const char *name = NULL;
        if (have_saved && memcmp(saved, list[i], 6) == 0) name = s_saved_bt_name;
        bt_add_device(name, list[i], "(已配对设备)", NULL);
    }
}

static void bt_rebuild_list(void)
{
    if (!s_bt_list) return;
    lv_obj_clean(s_bt_list);
    s_bt_cnt = 0;
    memset(s_bt_row_lbl, 0, sizeof(s_bt_row_lbl));
    memset(s_bt_row_mark, 0, sizeof(s_bt_row_mark));
    bt_add_saved_row();
    bt_add_bonded_rows();
}

static void bt_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    if (!settings_bt_ready()) return;
    if (event == ESP_BT_GAP_DISC_RES_EVT) {
        char name[64] = {0};
        for (int i = 0; i < param->disc_res.num_prop; i++) {
            esp_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
            if (p->type == ESP_BT_GAP_DEV_PROP_BDNAME && p->len > 0) {
                int l = p->len;
                if (l > 63) {
                    l = 63;
                }
                memcpy(name, p->val, l);
                name[l] = 0;
            } else if (p->type == ESP_BT_GAP_DEV_PROP_EIR && p->len > 0) {
                const uint8_t *eir = (const uint8_t *)p->val;
                int len = p->len;
                int pos = 0;
                while (pos + 2 <= len) {
                    uint8_t el = eir[pos];
                    if (el == 0 || pos + 1 + el > len) {
                        break;
                    }
                    uint8_t type = eir[pos + 1];
                    if ((type == 0x08 || type == 0x09) && name[0] == 0) {
                        int nl = el - 1;
                        if (nl > 63) {
                            nl = 63;
                        }
                        memcpy(name, &eir[pos + 2], nl);
                        name[nl] = 0;
                    }
                    pos += 1 + el;
                }
            }
        }
        if (example_lvgl_lock(50)) {
            if (s_bt_list && (!s_selecting || music_bt_waiting()) && settings_bt_ready() && !s_radio[RADIO_BT].busy)
                bt_disc_add(name, param->disc_res.bda);
            example_lvgl_unlock();
        }
    } else if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT) {
        bool inq = (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED);
        s_bt_searching = inq;
        if (example_lvgl_lock(50)) {
            if (inq) {
                if (s_bt_stat_lbl && (!s_selecting || music_bt_waiting()) && !s_radio[RADIO_BT].busy &&
                    !s_bt_scan_canceled) {
                    s_bt_retry_status = false;
                    s_bt_retry_shown = -1;
                    lv_label_set_text(s_bt_stat_lbl, "正在搜索...");
                }
            } else {
                bool quiet = s_bt_scan_timed_out || s_bt_scan_canceled ||
                             s_bt_disconnecting;
                s_bt_scan_timed_out = false;
                s_bt_scan_canceled = false;
                if (!quiet && s_bt_stat_lbl && (!s_selecting || music_bt_waiting()) &&
                    !s_radio[RADIO_BT].busy) {
                    lv_label_set_text(s_bt_stat_lbl, "搜索完成");
                }
            }
            example_lvgl_unlock();
        }
    } else if (event == ESP_BT_GAP_CFM_REQ_EVT) {
        /* 简单配对：自动确认 */
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
    } else if (event == ESP_BT_GAP_PIN_REQ_EVT) {
        /* 传统配对：固定 PIN 1234 */
        esp_bt_pin_code_t pin = {'1', '2', '3', '4'};
        esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
        bt_set_status("配对中（PIN 1234）...");
    } else if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
        ESP_LOGI(TAG, "GAP authentication status=%d", param->auth_cmpl.stat);
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            bt_set_status("配对成功");
        } else {
            bt_set_status("配对失败");
        }
    }
}

static esp_err_t bt_stop(void)
{
    s_radio[RADIO_BT].on = false;
    s_bt_searching = false;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
        esp_bt_gap_cancel_discovery();
        esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        music_bt_shutdown();
        if (s_spp_inited) {
            xSemaphoreTake(s_spp_down, 0);
            if (esp_spp_deinit() == ESP_OK && !xSemaphoreTake(s_spp_down, pdMS_TO_TICKS(1800)))
                ESP_LOGW(TAG, "SPP 关闭超时");
            s_spp_inited = false;
            s_spp_handle = 0;
        }
        ESP_RETURN_ON_ERROR(esp_bluedroid_disable(), TAG, "host disable");
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED)
        ESP_RETURN_ON_ERROR(esp_bluedroid_deinit(), TAG, "host deinit");
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED)
        ESP_RETURN_ON_ERROR(esp_bt_controller_disable(), TAG, "controller disable");
    return ESP_OK;
}

static esp_err_t bt_start(bool switching)
{
    if (!s_spp_down) s_spp_down = xSemaphoreCreateBinary();
    if (!s_spp_down) return ESP_ERR_NO_MEM;
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_bt_controller_init(&cfg), TAG, "controller init");
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED)
        ESP_RETURN_ON_ERROR(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT), TAG, "controller enable");
    ESP_RETURN_ON_ERROR(esp_bluedroid_init(), TAG, "host init");
    ESP_RETURN_ON_ERROR(esp_bluedroid_enable(), TAG, "host enable");
    ESP_RETURN_ON_ERROR(esp_bt_gap_register_callback(bt_gap_cb), TAG, "GAP");
    ESP_RETURN_ON_ERROR(esp_bt_gap_set_device_name("S31-FILEMGR"), TAG, "name");
    ESP_RETURN_ON_ERROR(esp_bt_gap_set_scan_mode(
        switching ? ESP_BT_NON_CONNECTABLE : ESP_BT_CONNECTABLE,
        switching ? ESP_BT_NON_DISCOVERABLE : ESP_BT_GENERAL_DISCOVERABLE), TAG, "scan mode");
    esp_spp_cfg_t spp_cfg = {.mode = ESP_SPP_MODE_CB};
    ESP_RETURN_ON_ERROR(esp_spp_register_callback(bt_spp_cb), TAG, "SPP callback");
    ESP_RETURN_ON_ERROR(esp_spp_enhanced_init(&spp_cfg), TAG, "SPP init");
    s_spp_inited = true;
    if (!music_bt_init()) return ESP_FAIL;
    s_radio[RADIO_BT].on = true;
    if (switching) {
        // Never redial the saved device while switching. Clear results from
        // the retired A2DP worker before submitting the new address.
        portENTER_CRITICAL(&s_result_lock);
        s_result=0;
        portEXIT_CRITICAL(&s_result_lock);
        ESP_LOGI(TAG,"BT switch: dialing selected peer");
        return music_bt_connect(s_selected_audio) ? ESP_OK : ESP_FAIL;
    }
    if (s_have_bt_cfg) {
        unsigned int b[6];
        if (sscanf(s_saved_bt_addr, "%x:%x:%x:%x:%x:%x",
                   &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
            for (int i = 0; i < 6; i++) s_spp_target[i] = (uint8_t)b[i];
            // Give an in-flight STA association a head start before paging.
            for (int i=0; i<25 && s_wifi_joining && !s_wifi_online; ++i)
                vTaskDelay(pdMS_TO_TICKS(100));
            music_bt_connect(s_spp_target);
        }
    }
    return ESP_OK;
}

static void bt_update_marks(void)
{
    if (!s_bt_list) return;
    esp_bd_addr_t saved;
    bool have_saved = s_saved_bt_addr[0] && bt_parse_addr(s_saved_bt_addr, saved);
    for (int i = 0; i < s_bt_cnt; i++) {
        if (!s_bt_row_mark[i]) continue;
        bool current = music_bt_is_current(s_bt_addrs[i]);
        const char *want = current ? "当前" :
            (have_saved && memcmp(saved, s_bt_addrs[i], 6) == 0) ? "上次成功" : "";
        if (strcmp(lv_label_get_text(s_bt_row_mark[i]), want) != 0) {
            lv_label_set_text(s_bt_row_mark[i], want);
            lv_obj_set_style_text_color(s_bt_row_mark[i], current ? C_GREEN : C_MUTED, 0);
        }
    }
}

static void bt_sync_controls(void)
{
    if (!s_bt_page) return;
    radio_t *r = &s_radio[RADIO_BT];
    bool available = settings_bt_ready() && s_radio_task && !r->busy;
    bool connecting = (s_selecting && !music_bt_waiting()) || s_bt_pending_connect ||
                      (available && music_bt_connecting());
    if (r->scan) {
        radio_enable_button(r->scan, available && !s_bt_searching && !connecting &&
                           !s_bt_disconnecting);
    }
    if (s_bt_disc_btn) {
        bool active = available && !s_bt_disconnecting &&
                      (music_bt_connected() || music_bt_connecting() || music_bt_waiting() ||
                       s_selecting || s_bt_pending_connect);
        radio_enable_button(s_bt_disc_btn, active);
    }
}

static void bt_disconnect_cb(lv_event_t *e)
{
    (void)e;
    if (!settings_bt_ready() || s_radio[RADIO_BT].busy) return;
    bool active = music_bt_connected() || music_bt_connecting() || music_bt_waiting() ||
                  s_selecting || s_bt_pending_connect;
    if (!active) {
        if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "当前未连接");
        bt_sync_controls();
        return;
    }
    s_bt_pending_connect = false;
    s_selecting = false;
    s_bt_retry_status = false;
    s_bt_retry_shown = -1;
    s_bt_disconnecting = true;
    s_bt_disconnect_deadline = lv_tick_get() + 5000U;
    portENTER_CRITICAL(&s_result_lock);
    s_result = 0;
    portEXIT_CRITICAL(&s_result_lock);
    if (s_bt_searching) {
        s_bt_scan_canceled = true;
        if (esp_bt_gap_cancel_discovery() != ESP_OK) s_bt_searching = false;
    }
    music_bt_disconnect();
    if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "正在断开...");
    bt_sync_controls();
}

/* 连接中禁止开始扫描；搜索中切换设备先等搜索停止，避免协议栈丢连接请求。 */
static void bt_tick(void)
{
    radio_t *r = &s_radio[RADIO_BT];
    if (!settings_bt_ready() || r->busy) return;

    bool connecting = music_bt_connecting();
    bool connected = music_bt_connected();
    if (s_bt_outbound_only && (!s_selecting || connected || music_bt_waiting())) {
        s_bt_outbound_only=false;
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE,ESP_BT_GENERAL_DISCOVERABLE);
    }

    /* 协议栈已进入连接流程时，若还在搜索则立即让路。 */
    if (s_bt_searching && connecting && !s_bt_scan_canceled) {
        s_bt_scan_canceled = true;
        if (esp_bt_gap_cancel_discovery() != ESP_OK) s_bt_searching = false;
    }

    if (s_bt_searching && (int32_t)(lv_tick_get() - s_bt_scan_deadline) >= 0) {
        s_bt_searching = false;
        s_bt_scan_timed_out = true;
        s_bt_scan_canceled = true;
        esp_bt_gap_cancel_discovery();
        if (!connecting) {
            s_bt_retry_status = false;
            s_bt_retry_shown = -1;
            if (s_bt_page && s_bt_stat_lbl) {
                lv_label_set_text(s_bt_stat_lbl, "搜索超时，请重试");
            }
        }
    }

    if (s_bt_pending_connect && !s_bt_searching) {
        esp_bd_addr_t addr;
        char name[64];
        memcpy(addr, s_bt_pending_addr, 6);
        bt_copy_name(name, sizeof(name), s_bt_pending_name);
        s_bt_pending_connect = false;
        bt_connect_start(addr, name);
        if (r->busy) return;
        connecting = music_bt_connecting();
        connected = music_bt_connected();
    }

    if (!s_bt_page || !s_bt_list) return;

    if (!s_bt_was_connecting && connecting && !s_bt_disconnecting) {
        s_bt_retry_status = true;
        s_bt_retry_shown = -1;
    }

    if (s_bt_disconnecting) {
        if (!connecting && !connected) {
            s_bt_disconnecting = false;
            if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "已断开");
        } else if ((int32_t)(lv_tick_get() - s_bt_disconnect_deadline) >= 0) {
            s_bt_disconnecting = false;
            if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "断开超时，请重试");
        }
    } else if (s_bt_retry_status) {
        if (connecting) {
            unsigned retries = music_bt_retries();
            if ((int)retries != s_bt_retry_shown) {
                s_bt_retry_shown = (int)retries;
                if (s_bt_stat_lbl) {
                    if (retries) {
                        lv_label_set_text_fmt(s_bt_stat_lbl,
                                              "连接中，正在重试（%u）...", retries);
                    } else {
                        lv_label_set_text(s_bt_stat_lbl, "连接中（蓝牙音频）...");
                    }
                }
            }
        } else if (music_bt_waiting()) {
            s_bt_retry_status=false;
            if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl,"等待重连，可扫描或断开");
        } else if (!s_selecting) {
            s_bt_retry_status = false;
            s_bt_retry_shown = -1;
            if (s_bt_stat_lbl) {
                lv_label_set_text(s_bt_stat_lbl,
                                  connected ? "蓝牙音频已连接" : "连接失败，请重试");
            }
        }
    } else if (!s_bt_was_connected && connected && !s_bt_searching) {
        if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl,"蓝牙音频已连接");
    } else if (s_bt_was_connected && !connected && !connecting && !s_bt_searching) {
        if (s_bt_stat_lbl) lv_label_set_text(s_bt_stat_lbl, "连接已断开");
    }

    s_bt_was_connecting = connecting;
    s_bt_was_connected = connected;

    bt_update_marks();
    bt_sync_controls();
}

static void bt_scan_cb(lv_event_t *e)
{
    (void)e;
    if (!s_bt_list || !settings_bt_ready() || s_radio[RADIO_BT].busy) return;
    if (s_bt_searching || (s_selecting && !music_bt_waiting()) || s_bt_pending_connect ||
        s_bt_disconnecting || music_bt_connecting()) {
        return;
    }
    s_bt_retry_status = false;
    s_bt_retry_shown = -1;
    s_bt_scan_timed_out = false;
    s_bt_scan_canceled = false;
    bt_rebuild_list();
    s_bt_searching = true;
    s_bt_scan_deadline = lv_tick_get() + BT_SCAN_TIMEOUT_MS;
    if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 10, 0) != ESP_OK) {
        s_bt_searching = false;
        lv_label_set_text(s_bt_stat_lbl, "请稍后再扫描");
    } else {
        lv_label_set_text(s_bt_stat_lbl, "正在搜索...");
    }
    bt_sync_controls();
}

static void bt_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_bt_page) {
        if (s_bt_searching && settings_bt_ready()) {
            s_bt_scan_canceled = true;
            esp_bt_gap_cancel_discovery();
        }
        lv_obj_del(s_bt_page);
        s_bt_page = NULL;
        s_bt_list = NULL;
        s_bt_stat_lbl = NULL;
        s_bt_disc_btn = NULL;
        memset(s_bt_row_lbl, 0, sizeof(s_bt_row_lbl));
        memset(s_bt_row_mark, 0, sizeof(s_bt_row_mark));
        s_bt_retry_status = false;
        s_bt_retry_shown = -1;
        s_bt_was_connecting = false;
        s_bt_was_connected = false;
        s_radio[RADIO_BT].scan = s_radio[RADIO_BT].power = NULL;
    }
}

static void bt_page_show(void)
{
    overlay_close();
    if (s_bt_page) return;
    s_bt_page = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_bt_page, 460, 460);
    lv_obj_set_pos(s_bt_page, 0, 0);
    lv_obj_set_style_bg_color(s_bt_page, C_PANEL, 0);
    lv_obj_set_style_border_width(s_bt_page, 0, 0);
    lv_obj_set_style_radius(s_bt_page, 0, 0);
    lv_obj_set_style_pad_all(s_bt_page, 4, 0);
    lv_obj_clear_flag(s_bt_page, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_bt_page);
    lv_label_set_text(title, s_bt_pick_audio ? "选择音乐输出" : "蓝牙");
    lv_obj_set_style_text_color(title, C_ACCENT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 8, 4);

    lv_obj_t *close = mk_btn(s_bt_page, "返回", 78, 44, C_BTN);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(close, bt_close_cb, LV_EVENT_CLICKED, NULL);

    s_bt_stat_lbl = lv_label_create(s_bt_page);
    lv_label_set_text(s_bt_stat_lbl, "点击设备手动切换");
    lv_obj_set_style_text_color(s_bt_stat_lbl, C_MUTED, 0);
    lv_obj_set_width(s_bt_stat_lbl, 436);
    lv_label_set_long_mode(s_bt_stat_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_bt_stat_lbl, LV_ALIGN_TOP_LEFT, 8, 46);

    lv_obj_t *scan = mk_btn(s_bt_page, "扫描", 88, 38, C_ACCENT);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, 0, 72);
    lv_obj_add_event_cb(scan, bt_scan_cb, LV_EVENT_CLICKED, NULL);

    s_bt_disc_btn = mk_btn(s_bt_page, "断开", 88, 38, C_RED);
    lv_obj_align(s_bt_disc_btn, LV_ALIGN_TOP_RIGHT, -96, 72);
    lv_obj_add_event_cb(s_bt_disc_btn, bt_disconnect_cb, LV_EVENT_CLICKED, NULL);

    s_bt_list = lv_obj_create(s_bt_page);
    lv_obj_set_size(s_bt_list, 452, 336);
    lv_obj_align(s_bt_list, LV_ALIGN_TOP_MID, 0, 112);
    lv_obj_set_style_bg_color(s_bt_list, lv_color_hex(0x0d1117), 0);
    lv_obj_set_style_border_width(s_bt_list, 0, 0);
    lv_obj_set_style_pad_all(s_bt_list, 6, 0);
    lv_obj_set_flex_flow(s_bt_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_bt_list, 8, 0);

    radio_add_button(RADIO_BT, s_bt_page, scan);
    set_cjk(s_bt_page);
    if (s_radio[RADIO_BT].busy) return;

    s_bt_scan_timed_out = false;
    s_bt_scan_canceled = false;
    s_bt_retry_shown = -1;
    if (settings_bt_ready()) {
        bt_rebuild_list();
        bool connecting = music_bt_connecting();
        bool connected = music_bt_connected();
        if (s_bt_disconnecting && !connecting && !connected) s_bt_disconnecting = false;
        s_bt_retry_status = connecting && !s_bt_disconnecting;
        s_bt_was_connecting = connecting;
        s_bt_was_connected = connected;

        if (s_bt_disconnecting) {
            lv_label_set_text(s_bt_stat_lbl, "正在断开...");
        } else if (connecting) {
            lv_label_set_text(s_bt_stat_lbl, "连接中（蓝牙音频）...");
        } else if (s_bt_searching) {
            lv_label_set_text(s_bt_stat_lbl, "正在搜索...");
        } else if (connected) {
            const char *name = NULL;
            for (int i = 0; i < s_bt_cnt; i++) {
                if (music_bt_is_current(s_bt_addrs[i])) {
                    name = s_bt_names[i];
                    break;
                }
            }
            if (name) lv_label_set_text_fmt(s_bt_stat_lbl, "已连接：%s", name);
            else lv_label_set_text(s_bt_stat_lbl, "蓝牙音频已连接");
        } else {
            lv_label_set_text(s_bt_stat_lbl, "点击设备手动切换，或点「扫描」搜索");
        }
    } else {
        s_bt_retry_status = false;
        s_bt_was_connecting = false;
        s_bt_was_connected = false;
        lv_label_set_text(s_bt_stat_lbl, "蓝牙未开启");
    }
    bt_update_marks();
    bt_sync_controls();
}

/* ================= 快捷设置面板 ================= */
static void vol_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    int v = lv_slider_get_value(sl);
    music_player_set_volume(v);
    if (s_vol_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "%d%%", v);
        lv_label_set_text(s_vol_lbl, b);
    }
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        appcfg_set_int("volume", v);
        ESP_LOGI(TAG, "音量设置: %d%%", v);
    }
}

static void bright_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    int v = lv_slider_get_value(sl);
    sensor_manual_light();
    app_set_brightness(v);
    if (s_bright_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "%d%%", v);
        lv_label_set_text(s_bright_lbl, b);
    }
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        appcfg_set_int("brightness", v);
        ESP_LOGI(TAG, "亮度设置: %d%%", v);
    }
}

static void quick_panel_show(void);

static void system_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_system) {
        lv_obj_del(s_system);
        s_system = NULL;
    }
}

static void system_action_cb(lv_event_t *e)
{
    switch ((theme_home_action_t)(intptr_t)lv_event_get_user_data(e)) {
    case THEME_HOME_ACTION_WIFI: app_open(APP_WIFI); break;
    case THEME_HOME_ACTION_BLUETOOTH: app_open(APP_BT); break;
    case THEME_HOME_ACTION_ABOUT: app_open(APP_ABOUT); break;
    case THEME_HOME_ACTION_RESCAN: {
        int count = filemgr_rescan();
        int songs = music_ui_rescan();
        int videos = video_ui_rescan();
        lv_obj_t *label = theme_button_label(lv_event_get_target(e));
        if (label) {
            if (count < 0) lv_label_set_text(label, "扫描失败");
            else if (songs < 0 || videos < 0) lv_label_set_text(label, "部分未扫描");
            else lv_label_set_text_fmt(label, "音乐%d 视频%d", songs, videos);
        }
        break;
    }
    case THEME_HOME_ACTION_SETTINGS: app_open(APP_QUICK); break;
    default: break;
    }
}

void settings_open_system(void)
{
    overlay_close();
    if (s_system) {
        lv_obj_move_foreground(s_system);
        return;
    }
    s_system = theme_menu_create(MENU_SETTINGS, system_close_cb);
    theme_menu_bind(s_system, "wifi", system_action_cb, THEME_HOME_ACTION_WIFI);
    theme_menu_bind(s_system, "bluetooth", system_action_cb, THEME_HOME_ACTION_BLUETOOTH);
    theme_menu_bind(s_system, "rescan", system_action_cb, THEME_HOME_ACTION_RESCAN);
    theme_menu_bind(s_system, "about", system_action_cb, THEME_HOME_ACTION_ABOUT);
    theme_menu_bind(s_system, "openQuick", system_action_cb, THEME_HOME_ACTION_SETTINGS);
    sensor_settings_attach(s_system);
}

static lv_obj_t *quick_slider(const char *slider, const char *label, int value, lv_event_cb_t cb)
{
    lv_obj_t *sl = theme_menu_item(s_quick, slider);
    lv_obj_t *lbl = theme_menu_item(s_quick, label);
    if (sl) {
        lv_slider_set_value(sl, value, LV_ANIM_OFF);
        lv_obj_add_event_cb(sl, cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(sl, cb, LV_EVENT_RELEASED, NULL);
    }
    if (lbl) lv_label_set_text_fmt(lbl, "%d%%", value);
    return lbl;
}

static void quick_panel_show(void)
{
    if (s_quick) return;
    s_quick = theme_menu_create(MENU_QUICK, backdrop_cb);
    s_bright_lbl = quick_slider("light", "lightValue", app_get_brightness(), bright_slider_cb);
    sensor_quick_bind(s_quick);
    s_vol_lbl = quick_slider("sound", "soundValue", music_player_get_volume(), vol_slider_cb);
    s_radio[RADIO_WIFI].quick = theme_menu_bind(s_quick, "wifiPower", radio_click, RADIO_WIFI);
    s_radio[RADIO_BT].quick = theme_menu_bind(s_quick, "btPower", radio_click, RADIO_BT);
    for (int i = 0; i < RADIO_COUNT; i++) radio_refresh(i);
}

/* ================= 下拉手势检测 ================= */
static lv_indev_t *s_indev = NULL;
static bool s_pressed = false;
static bool s_track = false;
static bool s_track_up = false;
static lv_coord_t s_start_y = 0;
static settings_pullup_cb_t s_pullup_cb = NULL;

#define PULL_ZONE_Y   40
#define PULL_DIST     60
#define PULLUP_ZONE_Y 380
#define PULLUP_DIST   50

void settings_set_pullup_cb(settings_pullup_cb_t cb)
{
    s_pullup_cb = cb;
}

bool settings_overlay_active(void)
{
    return (s_system != NULL) || (s_quick != NULL) || (s_wifi_page != NULL) || (s_bt_page != NULL) || (s_input != NULL);
}

static void pull_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_selecting && !s_radio[RADIO_BT].busy) finish_audio_selection();
    for (int i = 0; i < RADIO_COUNT; i++) {
        if (atomic_exchange(&s_radio[i].done, false)) {
            if (i==RADIO_BT) {
                s_bt_outbound_only=s_bt_switching && !s_radio[i].failed;
                if (s_radio[i].failed) s_selecting=false;
                s_bt_switching=false;
            }
            s_radio[i].busy = false;
            radio_refresh(i);
        }
    }
    if (atomic_exchange(&s_scan_done, false)) wifi_scan_finish();
    static bool was_online;
    bool online=atomic_load(&s_wifi_online);
    if (was_online!=online) {
        was_online=online;
        if (s_radio[RADIO_WIFI].quick && !s_radio[RADIO_WIFI].power) radio_refresh(RADIO_WIFI);
    }
    unsigned due=atomic_load(&s_wifi_retry_at);
    if (due && settings_wifi_ready() && !s_radio[RADIO_WIFI].busy && !s_scanning &&
        (int32_t)(wifi_ms()-due)>=0 && atomic_compare_exchange_strong(&s_wifi_retry_at,&due,0))
        xTaskNotify(s_radio_task,WIFI_RETRY_BIT,eSetBits);
    bt_tick();
    if (!s_indev) {
        s_indev = lv_indev_get_next(NULL);
        if (!s_indev) {
            return;
        }
    }
    lv_point_t p;
    lv_indev_get_point(s_indev, &p);
    bool pressed = (s_indev->proc.state == LV_INDEV_STATE_PRESSED);

    // A diagonal page swipe must not also open a system panel. Keep
    // tracking the press until release even if it closes the reader.
    if ((app_current() == APP_BOOKS && books_reading()) || app_current() == APP_GALLERY) {
        s_track = s_track_up = false;
        s_pressed = pressed;
        return;
    }
    if (pressed && !s_pressed) {
        s_start_y = p.y;
        s_track = (p.y < PULL_ZONE_Y) && !s_wifi_page && !s_bt_page && !s_input;
        s_track_up = (p.y > PULLUP_ZONE_Y);
    }
    if (pressed && s_track && (p.y - s_start_y) > PULL_DIST) {
        ESP_LOGI(TAG, "下拉触发 y=%d", (int)p.y);
        s_track = false;
        app_open(APP_QUICK);
    }
    if (pressed && s_track_up && (s_start_y - p.y) > PULLUP_DIST) {
        ESP_LOGI(TAG, "上拉触发 y=%d", (int)p.y);
        s_track_up = false;
        if (s_pullup_cb && !settings_overlay_active()) {
            s_pullup_cb();
        }
    }
    if (!pressed) {
        s_track = false;
        s_track_up = false;
    }
    s_pressed = pressed;
}


static void radio_enable_button(lv_obj_t *button, bool enable)
{
    if (enable) lv_obj_clear_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void radio_refresh(int id)
{
    radio_t *r = &s_radio[id];
    bool on = r->on;
    bool available = !r->busy && s_radio_task;
    bool failed = !r->busy && r->failed;
    const char *progress = id==RADIO_BT && s_bt_switching ? "切换设备中..." :
                           r->target ? "开启中..." : "关闭中...";
    const char *state = r->busy ? progress : failed ? (on ? "开!" : "关!") : on ? "开" : "关";
    if (id==RADIO_WIFI && on && !r->busy && !failed)
        state=s_wifi_online?"已连接":"未连接";
    if (r->quick) {
        const theme_menu_element_t *item = lv_obj_get_user_data(r->quick);
        lv_label_set_text_fmt(theme_button_label(r->quick), "%s %s", item->title, state);
        theme_menu_select(r->quick, on && !r->busy);
        radio_enable_button(r->quick, available);
    }
    if (!r->power) return;
    lv_obj_t *status = id == RADIO_WIFI ? s_wifi_stat_lbl : s_bt_stat_lbl;
    lv_label_set_text(lv_obj_get_child(r->power, 0), r->busy ? progress : on ? "关闭" : "开启");
    lv_obj_set_style_bg_color(r->power, on ? C_BTN : C_GREEN, 0);
    radio_enable_button(r->power, available);
    if (id == RADIO_BT) {
        bt_sync_controls();
    } else {
        radio_enable_button(r->scan, available && on && !s_scanning);
    }
    lv_obj_clean(id == RADIO_WIFI ? s_wifi_list : s_bt_list);
    if (id == RADIO_BT) {
        s_bt_cnt = 0;
        memset(s_bt_row_lbl, 0, sizeof(s_bt_row_lbl));
        memset(s_bt_row_mark, 0, sizeof(s_bt_row_mark));
    } else {
        s_ap_cnt = 0;
    }
    if (r->busy) {
        lv_label_set_text(status, progress);
        return;
    }
    if (on && id == RADIO_BT) bt_rebuild_list();
    if (!s_radio_task || failed) lv_label_set_text(status, "操作失败，请重试");
    else if (r->save_failed) lv_label_set_text(status, "开关状态保存失败");
    else if (!on) lv_label_set_text(status, "已关闭");
    else if (id == RADIO_BT) {
        bool connecting = music_bt_connecting();
        s_bt_retry_status = connecting && !s_bt_disconnecting;
        s_bt_retry_shown = -1;
        if (connecting) lv_label_set_text(status, "连接中（蓝牙音频）...");
        else lv_label_set_text_fmt(status, "已开启  %s", music_bt_state_str());
    } else if (s_scanning) lv_label_set_text(status, "扫描中...");
    else if (s_wifi_joining) lv_label_set_text(status,"正在连接已保存网络");
    else if (s_wifi_online) lv_label_set_text(status,"已连接（已获取 IP）");
    else wifi_scan_and_show();
}

static void radio_request(int id, bool on, bool remember)
{
    radio_t *r = &s_radio[id];
    if (r->busy || !s_radio_task) return;
    r->busy = true;
    r->target = on;
    r->remember = remember;
    if (id == RADIO_WIFI) s_scanning = false;
    if (id == RADIO_BT) {
        s_selecting = false;
        s_bt_pending_connect = false;
        s_bt_retry_status = false;
        s_bt_retry_shown = -1;
        s_bt_disconnecting = false;
        s_bt_was_connecting = false;
        s_bt_was_connected = false;
        s_bt_scan_timed_out = false;
        s_bt_scan_canceled = false;
    }
    radio_refresh(id);
    xTaskNotify(s_radio_task, 1U << id, eSetBits);
}

static void radio_click(lv_event_t *e)
{
    int id = (intptr_t)lv_event_get_user_data(e);
    radio_request(id, !s_radio[id].on, true);
}

static esp_err_t radio_save(const radio_t *r)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("radios", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, r->key, r->on);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

/* 驱动启停、蓝牙回调收尾和 NVS 写入均在内部 RAM 栈执行，不阻塞 UI。 */
static void radio_worker(void *arg)
{
    (void)arg;
    uint32_t bits;
    for (;;) {
        TickType_t wait = s_radio[RADIO_WIFI].on ? pdMS_TO_TICKS(5000) : portMAX_DELAY;
        if (xTaskNotifyWait(0, UINT32_MAX, &bits, wait) != pdTRUE) {
            wifi_ap_record_t ap;
            bool valid = s_wifi_online && !s_wifi_joining &&
                         esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
            wifi_rf_update(valid ? ap.rssi : 0);
            continue;
        }
        if (s_radio[RADIO_WIFI].on && (bits & (WIFI_RF_RESET_BIT | WIFI_RETRY_BIT)))
            wifi_rf_update(0);
        if ((bits&WIFI_RETRY_BIT) && !(bits&(1U<<RADIO_WIFI)) &&
            settings_wifi_ready() && !s_wifi_online && !s_wifi_joining && !s_wifi_retry_at) {
            if (s_scanning) wifi_retry_later();
            else wifi_join();
        }
        for (int i = 0; i < RADIO_COUNT; i++) {
            if (!(bits & (1U << i))) continue;
            radio_t *r = &s_radio[i];
            esp_err_t err;
            if (i == RADIO_WIFI) {
                err = wifi_power(r->target);
            } else {
                if (s_bt_switching) {
                    // Closing A2DP alone can leave ACL/AVRCP slots occupied
                    // (HCI 0x09/0x0b). Rebuild BT only, retaining NVS bonds.
                    ESP_LOGI(TAG,"BT switch: releasing previous links");
                    err=bt_stop();
                    if (err==ESP_OK && esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_INITED)
                        err=esp_bt_controller_deinit();
                    if (err==ESP_OK) err=bt_start(true);
                } else err = r->target ? bt_start(false) : bt_stop();
                if (err != ESP_OK) {
                    if (r->target) bt_stop();
                    r->on = esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED;
                }
            }
            r->failed = err != ESP_OK;
            r->save_failed = !r->failed && r->remember && radio_save(r) != ESP_OK;
            if (r->save_failed) ESP_LOGW(TAG, "NVS 保存开关失败 %s", r->key);
            ESP_LOGI(TAG, "radio %s target=%d on=%d %s", r->key, r->target, r->on, esp_err_to_name(err));
            settings_log_mem(r->key);
            r->done = true;
        }
    }
}

static void radio_init(void)
{
    uint8_t wanted[RADIO_COUNT] = {s_have_wifi_cfg, s_have_bt_cfg};
    nvs_handle_t handle;
    if (nvs_open("radios", NVS_READONLY, &handle) == ESP_OK) {
        for (int i = 0; i < RADIO_COUNT; i++)
            nvs_get_u8(handle, s_radio[i].key, &wanted[i]);
        nvs_close(handle);
    }
    ESP_LOGI(TAG, "radio restore wifi=%d bt=%d", wanted[RADIO_WIFI], wanted[RADIO_BT]);
    if (xTaskCreate(radio_worker, "radio", 6144, NULL, 5, &s_radio_task) != pdPASS) {
        ESP_LOGE(TAG, "无法创建无线控制任务");
        return;
    }
    for (int i = 0; i < RADIO_COUNT; i++)
        if (!diag_safe() && wanted[i]) radio_request(i, true, false);
}

void settings_init(void)
{
    /* Wi-Fi/蓝牙/PHY 校准都需要 NVS，开机先初始化 */
    esp_err_t nvs_e = nvs_flash_init();
    if (nvs_e != ESP_OK) diag_event(DIAG_NVS_ERROR, nvs_e);
    cfg_load();
    sensor_ui_start();
    lv_indev_t *ind = lv_indev_get_next(NULL);
    ESP_LOGI(TAG, "设置系统初始化 indev=%p", ind);
    lv_timer_create(pull_timer_cb, 30, NULL);
    settings_log_mem("settings_init");
    if (nvs_e == ESP_OK) radio_init();
    ESP_LOGI(TAG, "设置系统已就绪（顶部下拉呼出）");
}

/* ---- 供桌面启动器调用的入口 ---- */
void settings_open_panel(void)
{
    quick_panel_show();
}

void settings_open_wifi(void)
{
    wifi_page_show();
}

void settings_open_bt(void)
{
    s_bt_pick_audio = false;
    bt_page_show();
}

bool settings_wifi_ready(void)
{
    return s_radio[RADIO_WIFI].on;
}

bool settings_bt_ready(void)
{
    return s_radio[RADIO_BT].on;
}

/* 打开蓝牙页，点击设备时选择音乐输出（A2DP） */
void settings_open_bt_audio(void)
{
    s_bt_pick_audio = true;
    bt_page_show();
}
