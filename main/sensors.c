#include "sensors.h"
#include "sensor_math.h"
#include "shake.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "sensors"
#define IO_MS 15
#define RETRY_MS 5000
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static sensor_sample_t latest;

sensor_sample_t sensors_read(void)
{
    portENTER_CRITICAL(&lock);
    sensor_sample_t copy = latest;
    portEXIT_CRITICAL(&lock);
    return copy;
}

static i2c_master_dev_handle_t attach(i2c_master_bus_handle_t bus, uint8_t addr)
{
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
        .scl_speed_hz = addr == 0x62 ? 100000 : 400000,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) {
        ESP_LOGW(TAG, "No handle for 0x%02x", addr);
        return NULL;
    }
    return dev;
}

static bool reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *data, size_t n)
{
    return dev && i2c_master_transmit_receive(dev, &reg, 1, data, n, IO_MS) == ESP_OK;
}

static bool sensor_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val, size_t n)
{
    uint8_t data[] = {reg, val};
    return dev && i2c_master_transmit(dev, data, n, IO_MS) == ESP_OK;
}

static bool battery(i2c_master_dev_handle_t dev, sensor_sample_t *s)
{
    // Only clear SLEEP. Never install an unverified cell profile or restart the gauge.
    // Match the board monitor's first transaction (VERSION before VCELL/SOC).
    uint8_t raw[3] = {0}, mode = 0, version = 0, config = 0;
    bool ver = reg_read(dev, 0x00, &version, 1);
    bool cell = reg_read(dev, 0x02, raw, 2);
    bool charge = reg_read(dev, 0x04, raw+2, 1);
    bool state = reg_read(dev, 0x0a, &mode, 1);
    bool cfg = reg_read(dev, 0x08, &config, 1);
    if (state && mode == 0xc0 && ver && cfg) {
        bool sent = sensor_write(dev, 0x0a, 0, 2);
        ESP_LOGI(TAG, "CW2015 wake from sleep: %s", sent ? "sent" : "failed");
        // Discard the pre-wake zero sample and allow the gauge to settle.
        return false;
    }
    unsigned adc = ((unsigned)raw[0] << 8) | raw[1];
    bool ok = cell && charge && (!state || (mode & 0xc0) != 0xc0) &&
              battery_decode(raw, &s->millivolts, &s->percent);
    static unsigned samples;
    if (samples++ < 4 || ok != s->battery_ok || (!ok && samples % 12 == 0))
        ESP_LOGI(TAG, "CW2015 reads=%d%d%d%d%d ver=%02x cell=%u mv=%u soc=%u mode=%02x cfg=%02x valid=%d",
                 ver, cell, charge, state, cfg, version, adc, (adc*305+500)/1000, raw[2], mode, config, ok);
    return ok;
}

static bool mag_start(i2c_master_dev_handle_t dev)
{
    uint8_t id;
    // QMC5883P: standby, +/-8 G, normal mode at 50 Hz.
    return reg_read(dev, 0, &id, 1) && id == 0x80 &&
           sensor_write(dev, 0x0a, 0, 2) && sensor_write(dev, 0x0b, 0x08, 2) && sensor_write(dev, 0x0a, 0x05, 2);
}

static int16_t axis(const uint8_t *p) { return (int16_t)(p[0] | (p[1] << 8)); }

static bool mag_poll(i2c_master_dev_handle_t dev, sensor_sample_t *s, shake_t *detector,
                     uint32_t now, uint32_t *last)
{
    uint8_t status, raw[6];
    if (!reg_read(dev, 0x09, &status, 1)) return false;
    if (!(status & 1)) return now - *last < 500;
    if (!reg_read(dev, 0x01, raw, 6)) return false;
    if (status & 2) return now - *last < 500;
    *last = now;
    s->mag_ok = true;
    s->x = axis(raw);
    s->y = axis(raw+2);
    s->z = axis(raw+4);
    if (shake_feed(detector, now, s->x, s->y, s->z)) {
        s->shake_ms = now;
        ++s->shake_count;
        ESP_LOGI(TAG, "Shake candidate %u", (unsigned)s->shake_count);
    }
    return true;
}

static void sensor_task(void *arg)
{
    (void)arg;
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_1, .sda_io_num = GPIO_NUM_42, .scl_io_num = GPIO_NUM_43,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_new_master_bus(&cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Sensor bus unavailable: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    i2c_master_dev_handle_t bat = attach(bus, 0x62), light = attach(bus, 0x23), mag = attach(bus, 0x2c);
    bool measuring = false, running = false;
    sensor_sample_t s = {0};
    shake_t detector = {0};
    int64_t next_bat = 0, next_light = 0, next_mag = 0;
    uint32_t last_mag = 0;
    for (;;) {
        int64_t now = esp_timer_get_time() / 1000;
        if (now >= next_bat) {
            s.battery_ok = battery(bat, &s);
            next_bat = now + RETRY_MS;
        }
        if (now >= next_light) {
            if (!measuring) {
                measuring = sensor_write(light, 0x01, 0, 1) && sensor_write(light, 0x10, 0, 1);
                next_light = now + (measuring ? 200 : RETRY_MS);
            } else {
                uint8_t raw[2];
                measuring = i2c_master_receive(light, raw, 2, IO_MS) == ESP_OK;
                s.light_ok = measuring;
                if (measuring) s.lux = light_lux(raw[0], raw[1]);
                next_light = now + (measuring ? 480 : RETRY_MS);
            }
        }
        if (now >= next_mag) {
            if (!running) {
                running = mag_start(mag);
                last_mag = (uint32_t)now;
                detector = (shake_t){0};
            } else {
                running = mag_poll(mag, &s, &detector, (uint32_t)now, &last_mag);
            }
            if (!running) {
                s.mag_ok = false;
                next_mag = now + RETRY_MS;
            }
        }
        portENTER_CRITICAL(&lock);
        latest = s;
        portEXIT_CRITICAL(&lock);
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

void sensors_start(void)
{
    if (xTaskCreate(sensor_task, "sensors", 4096, NULL, 2, NULL) != pdPASS)
        ESP_LOGW(TAG, "Sensor worker unavailable");
}
