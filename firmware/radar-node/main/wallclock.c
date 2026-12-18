#include "wallclock.h"

#include <sys/time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "sdkconfig.h"

/* 1 de enero de 2025: antes de eso el reloj no se puso en hora (arranca en 1970). */
#define MIN_VALID_EPOCH 1735689600

static const char *TAG = "wallclock";

void wallclock_start(void)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_RADAR_NODE_SNTP_SERVER);
    const esp_err_t err = esp_netif_sntp_init(&config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sntp_init_failed err=%s", esp_err_to_name(err));
    }
}

double wallclock_now(void)
{
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0 || tv.tv_sec < MIN_VALID_EPOCH) {
        return 0;
    }
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}
