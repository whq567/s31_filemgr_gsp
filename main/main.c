/*
 * SPDX-FileCopyrightText: Copyright 2026 OSPTEK
 * SPDX-License-Identifier: CC-BY-4.0
 *
 * https://github.com/osptek
 */

#include <stdio.h>
#include <stdatomic.h>
#include "video_lcd.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include "esp_private/esp_clk.h"
#include "power_policy.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"

bool example_lvgl_lock(int timeout_ms);
void example_lvgl_unlock(void);
#include "filemgr.h"
#include "settings.h"
#include "home.h"
#include "music_ui.h"
#include "video_ui.h"
#include "video_player.h"
#include "appcfg.h"
#include "music_player.h"
#include "sys_diag.h"
#include "pet_reply.h"
#include "apps.h"
#include "sensors.h"
#include "desk_clock.h"

#include "lvgl.h"
#include "lv_demos.h"

#include "esp_lcd_co5300.h"
#include "esp_lcd_touch_cst820.h"

static const char *TAG = "example";

static const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "EFUSE";
    case ESP_RST_PWR_GLITCH: return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
    default: return "UNKNOWN";
    }
}

/* 屏幕面板句柄（供设置界面调节亮度用） */
static esp_lcd_panel_handle_t s_panel = NULL;
static int s_brightness = 80;
static bool clock_dim;

void app_clock_dim(bool dim)
{
    clock_dim = dim;
    int value = dim && s_brightness > 5 ? 5 : s_brightness;
    ESP_LOGI("clock", "Clock standby=%d brightness=%d%%", dim, value);
    if (s_panel) esp_lcd_panel_co5300_set_brightness(s_panel, (uint8_t)value);
}

void app_set_brightness(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_brightness = percent;
    if (s_panel && !clock_dim) {
        esp_lcd_panel_co5300_set_brightness(s_panel, (uint8_t)percent);
    }
}

int app_get_brightness(void)
{
    return s_brightness;
}
static SemaphoreHandle_t lvgl_mux = NULL;

#define EXAMPLE_LCD_HOST    SPI2_HOST
#define EXAMPLE_LCD_PIXEL_CLOCK_HZ  (40 * 1000 * 1000)

#define EXAMPLE_TOUCH_I2C_NUM  I2C_NUM_0
#define EXAMPLE_TOUCH_I2C_CLK_HZ    (400 * 1000)

#define LCD_BIT_PER_PIXEL       (16)

#define EXAMPLE_LCD_H_RES              460
#define EXAMPLE_LCD_V_RES              460
#define EXAMPLE_LCD_X_GAP              10
#define EXAMPLE_LCD_Y_GAP              0

#define EXAMPLE_PIN_NUM_LCD_CS            (GPIO_NUM_4)
#define EXAMPLE_PIN_NUM_LCD_PCLK          (GPIO_NUM_5)
#define EXAMPLE_PIN_NUM_LCD_DATA0         (GPIO_NUM_6)
#define EXAMPLE_PIN_NUM_LCD_DATA1         (GPIO_NUM_7)
#define EXAMPLE_PIN_NUM_LCD_DATA2         (GPIO_NUM_8)
#define EXAMPLE_PIN_NUM_LCD_DATA3         (GPIO_NUM_9)
#define EXAMPLE_PIN_NUM_LCD_RST           (GPIO_NUM_3)
#define EXAMPLE_PIN_NUM_LCD_TE            (GPIO_NUM_2) //未使用
#define EXAMPLE_PIN_NUM_LCD_EN            (GPIO_NUM_10) /* S31 专有：VCI_EN 高有效 */

#define EXAMPLE_PIN_NUM_TOUCH_SCL         (GPIO_NUM_11)
#define EXAMPLE_PIN_NUM_TOUCH_SDA         (GPIO_NUM_12)
#define EXAMPLE_PIN_NUM_TOUCH_RST         (GPIO_NUM_13)
#define EXAMPLE_PIN_NUM_TOUCH_INT         (GPIO_NUM_14)

esp_lcd_touch_handle_t tp = NULL;

#define EXAMPLE_LVGL_TICK_PERIOD_MS    5
#define EXAMPLE_LVGL_TASK_MAX_DELAY_MS 500
#define EXAMPLE_LVGL_TASK_MIN_DELAY_MS 1
#define EXAMPLE_LVGL_TASK_STACK_SIZE   (10 * 1024)
#define EXAMPLE_LVGL_TASK_PRIORITY     2

static SemaphoreHandle_t s_video_done;
static atomic_bool s_video_dma;

static bool example_notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    lv_disp_drv_t *disp_driver = (lv_disp_drv_t *)user_ctx;
    if (atomic_load(&s_video_dma)) {
        BaseType_t wake = pdFALSE;
        xSemaphoreGiveFromISR(s_video_done, &wake);
        return wake == pdTRUE;
    }
    lv_disp_flush_ready(disp_driver);
    return false;
}

static uint64_t flushed_pixels;

bool video_lcd_present(const lv_area_t *a, const uint8_t *pixels)
{
    lv_disp_drv_t *drv = lv_disp_get_default()->driver;
    if (!s_video_done || drv->draw_buf->flushing || a->x1 < 0 || a->y1 < 0 ||
        a->x2 >= drv->hor_res || a->y2 >= drv->ver_res ||
        ((a->x1 | a->y1 | (a->x2+1) | (a->y2+1)) & 1)) return false;
    // No LVGL flush can start while this timer holds the display lock.
    atomic_store(&s_video_dma, true);
    esp_err_t err = esp_lcd_panel_draw_bitmap(drv->user_data, a->x1, a->y1,
                                              a->x2+1, a->y2+1, pixels);
    if (err == ESP_OK) {
        xSemaphoreTake(s_video_done, portMAX_DELAY);
        flushed_pixels += lv_area_get_size(a);
    }
    atomic_store(&s_video_dma, false);
    return err == ESP_OK;
}

static void example_lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    flushed_pixels += lv_area_get_size(area);
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t) drv->user_data;
    const int offsetx1 = area->x1;
    const int offsetx2 = area->x2;
    const int offsety1 = area->y1;
    const int offsety2 = area->y2;

    // 将缓冲区的内容复制到显示的特定区域
    esp_lcd_panel_draw_bitmap(panel_handle, offsetx1, offsety1, offsetx2 + 1, offsety2 + 1, color_map);
}

void lvgl_port_rounder_callback(struct _lv_disp_drv_t * disp_drv, lv_area_t * area)
{
    uint16_t x1 = area->x1;
    uint16_t x2 = area->x2;

    uint16_t y1 = area->y1;
    uint16_t y2 = area->y2;

    // round the start of coordinate down to the nearest 2M number
    area->x1 = (x1 >> 1) << 1;
    area->y1 = (y1 >> 1) << 1;
    // round the end of coordinate up to the nearest 2N+1 number
    area->x2 = ((x2 >> 1) << 1) + 1;
    area->y2 = ((y2 >> 1) << 1) + 1;
}

/* 在 LVGL 中旋转屏幕时，旋转显示和触摸。 更新驱动程序参数时调用 */
static void example_lvgl_update_cb(lv_disp_drv_t *drv)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t) drv->user_data;

    switch (drv->rotated) {
    case LV_DISP_ROT_NONE:
        // 旋转液晶显示屏
        esp_lcd_panel_swap_xy(panel_handle, false);
        esp_lcd_panel_mirror(panel_handle, false, false);
        // 旋转液晶触摸
        esp_lcd_touch_set_swap_xy(tp, false);   
        esp_lcd_touch_set_mirror_x(tp, false);
        esp_lcd_touch_set_mirror_y(tp, false);
        break;
    case LV_DISP_ROT_90:
        // 旋转液晶显示屏
        esp_lcd_panel_swap_xy(panel_handle, true);
        esp_lcd_panel_mirror(panel_handle, true, false);
        // 旋转液晶触摸
        esp_lcd_touch_set_swap_xy(tp, false);
        esp_lcd_touch_set_mirror_x(tp, true);
        esp_lcd_touch_set_mirror_y(tp, true);
        break;
    case LV_DISP_ROT_180:
        // 旋转液晶显示屏
        esp_lcd_panel_swap_xy(panel_handle, false);
        esp_lcd_panel_mirror(panel_handle, true, true);
        // 旋转液晶触摸
        esp_lcd_touch_set_swap_xy(tp, false);   
        esp_lcd_touch_set_mirror_x(tp, false);
        esp_lcd_touch_set_mirror_y(tp, false);
        break;
    case LV_DISP_ROT_270:
        // 旋转液晶显示屏
        esp_lcd_panel_swap_xy(panel_handle, true);
        esp_lcd_panel_mirror(panel_handle, false, true);
        // 旋转液晶触摸
        esp_lcd_touch_set_swap_xy(tp, false);   
        esp_lcd_touch_set_mirror_x(tp, true);
        esp_lcd_touch_set_mirror_y(tp, true);
        break;
    }
}

static SemaphoreHandle_t touch_mux = NULL;

static void example_lvgl_touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *lv_data)
{
    esp_lcd_touch_handle_t tp = (esp_lcd_touch_handle_t)drv->user_data;
    if (!tp) { lv_data->state = LV_INDEV_STATE_REL; return; }

    // 创建结构体用于存储触点信息
    esp_lcd_touch_point_data_t point;
    uint8_t tp_cnt = 0;

    /* 1. 读取硬件原始数据 */
    if (xSemaphoreTake(touch_mux, 0) == pdTRUE) {
        esp_lcd_touch_read_data(tp);
        xSemaphoreGive(touch_mux); // 必须释放，防止死锁
    }

    /* 2. 获取解析后的触点数据 */
    // 这里我们只请求 1 个点 (max_point_cnt = 1)
    esp_err_t err = esp_lcd_touch_get_data(tp, &point, &tp_cnt, 1);

    /* 3. 反馈给 LVGL */
    if (desk_clock_filter_touch(err == ESP_OK && tp_cnt > 0)) {
        lv_data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (err == ESP_OK && tp_cnt > 0) {
        lv_data->point.x = point.x;
        lv_data->point.y = point.y;
        lv_data->state = LV_INDEV_STATE_PRESSED;
        
        // printf("x:%d,y:%d\n", point.x, point.y);
    } else {
        lv_data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void example_touch_isr_cb(esp_lcd_touch_handle_t tp)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xSemaphoreGiveFromISR(touch_mux, &xHigherPriorityTaskWoken);

    if (xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}


static void example_increase_lvgl_tick(void *arg)
{
    /* 告诉 LVGL 已经过去了多少毫秒*/
    lv_tick_inc(EXAMPLE_LVGL_TICK_PERIOD_MS);
}

bool example_lvgl_lock(int timeout_ms)   /* 供 filemgr.c 使用，去掉 static */
{
    assert(lvgl_mux && "bsp_display_start must be called first");

    const TickType_t timeout_ticks = (timeout_ms == -1) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(lvgl_mux, timeout_ticks) == pdTRUE;
}

void example_lvgl_unlock(void)
{
    assert(lvgl_mux && "bsp_display_start must be called first");
    xSemaphoreGive(lvgl_mux);
}

// Called only from LVGL, where the current application and dim state are owned.
static void update_power_policy(void)
{
    static int last_max;
    static int64_t retry_after;
    app_id_t app=app_current();
    if (app==APP_COUNT) return;
    bool music=clock_dim && !music_player_is_paused() && music_player_current()[0];
    int max=power_ceiling_mhz(video_player_decoding(),app==APP_PET,music,clock_dim);
    if (last_max==max || esp_timer_get_time()<retry_after) return;
    const esp_pm_config_t cfg={
        .min_freq_mhz=80, .max_freq_mhz=max, .light_sleep_enable=false
    };
    esp_err_t err=esp_pm_configure(&cfg);
    if (err!=ESP_OK) {
        ESP_LOGW(TAG,"CPU policy %d MHz: %s",max,esp_err_to_name(err));
        retry_after=esp_timer_get_time()+5000000;
        return;
    }
    last_max=max;
    ESP_LOGI(TAG,"CPU range 80..%d MHz, active=%d MHz",max,esp_clk_cpu_freq()/1000000);
}

static void example_lvgl_port_task(void *arg)
{
    ESP_LOGI(TAG, "Starting LVGL task");
    uint32_t task_delay_ms = EXAMPLE_LVGL_TASK_MAX_DELAY_MS;
    int64_t window_start = esp_timer_get_time();
    int64_t handler_time = 0;
    while (1) {
        // 由于 LVGL API 不是线程安全的，因此锁定互斥体
        if (example_lvgl_lock(-1)) {
            const int64_t start = esp_timer_get_time();
            task_delay_ms = lv_timer_handler();
            update_power_policy();
            const int64_t now = esp_timer_get_time();
            handler_time += now - start;
            const int64_t elapsed = now - window_start;
            if (elapsed >= 15000000) {
                ESP_LOGI(TAG, "Display: chip=%.1f C, LVGL wall=%.1f%%, refresh=%.2f MPix/s, brightness=%d%%, active_cpu=%d MHz",
                         video_chip_temperature(), 100.0 * handler_time / elapsed,
                         (double)flushed_pixels / elapsed, clock_dim && s_brightness>5 ? 5 : s_brightness,
                         esp_clk_cpu_freq()/1000000);
                window_start = now;
                handler_time = 0;
                flushed_pixels = 0;
            }
            // 释放互斥锁
            example_lvgl_unlock();
        }
        if (task_delay_ms > EXAMPLE_LVGL_TASK_MAX_DELAY_MS) {
            task_delay_ms = EXAMPLE_LVGL_TASK_MAX_DELAY_MS;
        } else if (task_delay_ms < EXAMPLE_LVGL_TASK_MIN_DELAY_MS) {
            task_delay_ms = EXAMPLE_LVGL_TASK_MIN_DELAY_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
    }
}

// co5300
static const co5300_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t []){0x00}, 1, 0},
    {0x11, (uint8_t []){0x00}, 0, 120},
    // {0x35, (uint8_t []){0x00}, 1, 0},
    {0xFE, (uint8_t []){0x00}, 1, 0},
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x3A, (uint8_t []){0x55}, 1, 0},
    {0x53, (uint8_t []){0x20}, 1, 0},
    {0x63, (uint8_t []){0xFF}, 1, 0},
    {0x2A, (uint8_t []){0x00, 0x00, 0x01, 0xBF}, 4, 0},
    {0x2B, (uint8_t []){0x00, 0x00, 0x01, 0x6F}, 4, 0},
    {0x29, (uint8_t []){0x00}, 0, 60},
    // {0x51, (uint8_t []){0xFF}, 1, 0},
    {0x51, (uint8_t []){0x00}, 1, 0},
    {0x58, (uint8_t []){0x07}, 1, 10},
};

static void config_tick(lv_timer_t *timer)
{
    (void)timer;
    appcfg_poll();
    pet_reply_reap();
    diag_tick();
}

void app_main(void)
{
    esp_reset_reason_t reset_reason = esp_reset_reason();
    diag_boot(reset_reason_name(reset_reason),
              reset_reason == ESP_RST_PANIC || reset_reason == ESP_RST_INT_WDT ||
              reset_reason == ESP_RST_TASK_WDT || reset_reason == ESP_RST_WDT ||
              reset_reason == ESP_RST_CPU_LOCKUP);
    ESP_LOGI(TAG, "本次启动复位原因: %s (%d)", reset_reason_name(reset_reason), (int)reset_reason);

    /* S31 专有：显示模块使能（VCI_EN 高有效），必须在面板初始化前拉高 */
    gpio_config_t en_cfg = {
        .pin_bit_mask = (1ULL << EXAMPLE_PIN_NUM_LCD_EN),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&en_cfg);
    gpio_set_level(EXAMPLE_PIN_NUM_LCD_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(100));

    static lv_disp_draw_buf_t disp_buf; // 包含称为绘制缓冲区的内部图形缓冲区
    s_video_done = xSemaphoreCreateBinary();
    static lv_disp_drv_t disp_drv;      //包含回调函数

    ESP_LOGI(TAG, "Initialize SPI bus");
    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(EXAMPLE_PIN_NUM_LCD_PCLK,
                                                                 EXAMPLE_PIN_NUM_LCD_DATA0,
                                                                 EXAMPLE_PIN_NUM_LCD_DATA1,
                                                                 EXAMPLE_PIN_NUM_LCD_DATA2,
                                                                 EXAMPLE_PIN_NUM_LCD_DATA3,
                                                                 EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * LCD_BIT_PER_PIXEL / 8);

    ESP_ERROR_CHECK(spi_bus_initialize(EXAMPLE_LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Install panel IO");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    const esp_lcd_panel_io_spi_config_t io_config = {                                     
        .cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS,                                      
        .dc_gpio_num = -1,                                      
        .spi_mode = 0,                                          
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ, //CO5300_MAX=50MHZ                           
        .trans_queue_depth = 10,                                
        .on_color_trans_done = example_notify_lvgl_flush_ready,                              
        .user_ctx = &disp_drv,                                     
        .lcd_cmd_bits = 32,                                     
        .lcd_param_bits = 8,                                    
        .flags = {
            .quad_mode = true,
            .psram_dma_direct = true,   /* LVGL 绘制缓冲放 PSRAM，DMA 直接读 */
        },
    };

    co5300_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds, // 如果使用自定义初始化命令，请取消注释这些行
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(co5300_lcd_init_cmd_t),
        .flags = {
            .use_qspi_interface = 1,
        },
    };

    // 将 LCD 连接到 SPI 总线
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)EXAMPLE_LCD_HOST, &io_config, &io_handle));

    esp_lcd_panel_handle_t panel_handle = NULL;
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = &vendor_config,
    };

    ESP_LOGI(TAG, "Install CO5300 panel driver");
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(io_handle, &panel_config, &panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel_handle, EXAMPLE_LCD_X_GAP, EXAMPLE_LCD_Y_GAP));
    // 在打开屏幕或背光之前，用户可以将预定义的图案刷新到屏幕上
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));
    ESP_ERROR_CHECK(esp_lcd_panel_co5300_set_brightness(panel_handle, 80));
    s_panel = panel_handle;

    ESP_LOGI(TAG, "Initialize I2C bus");
    i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = EXAMPLE_TOUCH_I2C_NUM,
        .scl_io_num = EXAMPLE_PIN_NUM_TOUCH_SCL,
        .sda_io_num = EXAMPLE_PIN_NUM_TOUCH_SDA,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t i2c_bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_config, &i2c_bus));

    /* ---------- S31 I2C 扫描：找触摸芯片 ---------- */
    ESP_LOGW(TAG, "I2C 扫描开始 (SDA=12, SCL=11)");
    for (uint8_t addr = 1; addr < 0x7F; addr++) {
        i2c_device_config_t dcfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 100000,
        };
        i2c_master_dev_handle_t dev = NULL;
        if (i2c_master_bus_add_device(i2c_bus, &dcfg, &dev) == ESP_OK) {
            uint8_t dummy;
            if (i2c_master_receive(dev, &dummy, 1, 50) == ESP_OK) {
                ESP_LOGW(TAG, "  >>> 发现设备 0x%02X", addr);
            }
            i2c_master_bus_rm_device(dev);
        }
    }
    ESP_LOGW(TAG, "I2C 扫描结束");

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST820_CONFIG();
    tp_io_config.scl_speed_hz = EXAMPLE_TOUCH_I2C_CLK_HZ;

    // Attach the TOUCH to the I2C bus
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &tp_io_config, &tp_io_handle));

    touch_mux = xSemaphoreCreateBinary();
    assert(touch_mux);

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = EXAMPLE_LCD_H_RES,
        .y_max = EXAMPLE_LCD_V_RES,
        .rst_gpio_num = EXAMPLE_PIN_NUM_TOUCH_RST,
        .int_gpio_num = EXAMPLE_PIN_NUM_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
        .interrupt_callback = example_touch_isr_cb,
    };

    ESP_LOGI(TAG, "Initialize touch controller CST820");
    if (esp_lcd_touch_new_i2c_cst820(tp_io_handle, &tp_cfg, &tp) != ESP_OK) {
        ESP_LOGW(TAG, "CST820 触摸不可用，继续无触摸运行");
        tp = NULL;
    }

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    // 分配 LVGL 使用的绘制缓冲区
    // Submit the entire video rectangle in one transfer; fall back on low PSRAM.
    unsigned rows = 344;
    lv_color_t *buf1 = NULL, *buf2 = NULL;
    size_t bytes;
    for (;;) {
        bytes = (EXAMPLE_LCD_H_RES * rows * sizeof(lv_color_t) + 63u) & ~63u;
        buf1 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        buf2 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf1 && buf2) break;
        if (rows == 92) {
            if (!buf1) { buf1 = buf2; buf2 = NULL; }
            if (!buf1) buf1 = heap_caps_malloc(bytes, MALLOC_CAP_DMA);
            assert(buf1);
            break;
        }
        heap_caps_free(buf1);
        heap_caps_free(buf2);
        rows = 92;
    }
    lv_disp_draw_buf_init(&disp_buf, buf1, buf2, EXAMPLE_LCD_H_RES * rows);
    ESP_LOGI(TAG, "LVGL draw: %u x %u rows", buf2 ? 2u : 1u, rows);

    ESP_LOGI(TAG, "Register display driver to LVGL");
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = EXAMPLE_LCD_H_RES;
    disp_drv.ver_res = EXAMPLE_LCD_V_RES;
    disp_drv.flush_cb = example_lvgl_flush_cb;
    disp_drv.rounder_cb = lvgl_port_rounder_callback;
    disp_drv.drv_update_cb = example_lvgl_update_cb;
    disp_drv.draw_buf = &disp_buf;
    disp_drv.user_data = panel_handle;
    lv_disp_t *disp = lv_disp_drv_register(&disp_drv);

    // 设置背景颜色为黑色
    lv_obj_t *default_scr = lv_disp_get_scr_act(disp);     // 获取当前活动屏幕
    if (default_scr) {
        lv_obj_remove_style_all(default_scr);               // 清除默认样式
        lv_obj_set_style_bg_color(default_scr, lv_color_black(), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(default_scr, LV_OPA_COVER, LV_STATE_DEFAULT);
        lv_obj_set_size(default_scr, LV_PCT(100), LV_PCT(100));
    }

    ESP_LOGI(TAG, "Install LVGL tick timer");
    // Keep LVGL time advancing independently of display refresh.
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &example_increase_lvgl_tick,
        .name = "lvgl_tick"
    };
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, EXAMPLE_LVGL_TICK_PERIOD_MS * 1000));

    static lv_indev_drv_t indev_drv;    // 输入设备驱动程序（触摸）
    if (tp) {
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.disp = disp;
    indev_drv.read_cb = example_lvgl_touch_cb;
    indev_drv.user_data = tp;
    
    lv_indev_drv_register(&indev_drv);
    }

    lvgl_mux = xSemaphoreCreateMutex();
    assert(lvgl_mux);
    /* 注意：LVGL 任务栈必须放内部 RAM —— UI 回调里会触发 NVS/flash 操作（关 cache 时不能在 PSRAM 栈上） */
    xTaskCreate(example_lvgl_port_task, "LVGL", EXAMPLE_LVGL_TASK_STACK_SIZE, NULL, EXAMPLE_LVGL_TASK_PRIORITY, NULL);

    ESP_LOGI(TAG, "Display LVGL demos");
    //由于 LVGL API 不是线程安全的，因此锁定互斥体
    if (example_lvgl_lock(-1)) {

       // lv_disp_set_rotation(NULL, LV_DISP_ROT_180);

        filemgr_init();         /* 文件管理器界面（应用；内部挂载 TF 卡） */
        diag_start();
        appcfg_init();          /* 读取 /sdcard/config/settings.txt */
        lv_timer_create(config_tick, 1000, NULL);
        app_set_brightness(appcfg_get_int("brightness", 80));
        sensors_start();
        music_player_set_volume(appcfg_get_int("volume", 100));
        ESP_LOGI(TAG, "亮度配置: %d%%", app_get_brightness());
        home_init();            /* 桌面（主界面） */
        settings_init();        /* 下拉设置面板 */
        music_ui_init();        /* 音乐播放器界面 */
        video_ui_init();        /* 视频播放器界面 */
        ESP_ERROR_CHECK(apps_start() ? ESP_OK : ESP_ERR_INVALID_STATE);
    
    
    

        // 释放互斥锁
        example_lvgl_unlock();
    }
}
