#include "desk_clock.h"
#include <time.h>
#include <sys/time.h>
#include "esp_netif_sntp.h"
#include "esp_log.h"

bool desk_clock_read(dial_time_t *now)
{
    return dial_from_epoch((int64_t)time(NULL), now);
}

bool desk_clock_set(const dial_time_t *value)
{
    int64_t seconds;
    if (!dial_to_epoch(value, &seconds)) return false;
    struct timeval tv = {.tv_sec = (time_t)seconds};
    return settimeofday(&tv, NULL) == 0;
}

static void synced(struct timeval *tv)
{
    (void)tv;
    ESP_LOGI("clock", "Network time synchronized");
}

// Invoked on the default ESP event loop only. Never wait for DNS or a reply
// on the LVGL thread. Reacquiring an address restarts the existing client.
void desk_clock_network_ready(void)
{
    static bool initialized;
    esp_err_t err;
    if (!initialized) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        config.wait_for_sync = false;
        config.sync_cb = synced;
        err = esp_netif_sntp_init(&config);
        initialized = err == ESP_OK;
    } else {
        err = esp_netif_sntp_start();
    }
    if (err != ESP_OK) ESP_LOGW("clock", "SNTP: %s", esp_err_to_name(err));
}
