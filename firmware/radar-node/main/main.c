/*
 * radar-node, fase 2 (en curso).
 *
 * Arranca, escribe en el log un banner de identidad, empieza a leer el LD2450
 * por la UART1 y después escribe un latido periódico por la consola
 * USB-Serial-JTAG con los contadores del radar. Lo que falta de la fase 2 es
 * la red, el aprovisionamiento y la OTA.
 *
 * Las líneas del log usan pares clave=valor (en inglés) para que las
 * herramientas puedan parsearlas.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "device_id.h"
#include "radar.h"

static const char *TAG = "radar-node";

static const char *reset_reason_str(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "power_on";
    case ESP_RST_EXT:
        return "external";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "int_wdt";
    case ESP_RST_TASK_WDT:
        return "task_wdt";
    case ESP_RST_WDT:
        return "other_wdt";
    case ESP_RST_DEEPSLEEP:
        return "deep_sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    case ESP_RST_USB:
        return "usb";
    case ESP_RST_JTAG:
        return "jtag";
    case ESP_RST_EFUSE:
        return "efuse";
    case ESP_RST_PWR_GLITCH:
        return "power_glitch";
    case ESP_RST_CPU_LOCKUP:
        return "cpu_lockup";
    case ESP_RST_UNKNOWN:
    default:
        return "unknown";
    }
}

static void log_boot_banner(void)
{
    /* La MAC de la estación Wi-Fi es la que muestra el router: así el id se
     * encuentra fácil en la lista de clientes DHCP. */
    uint8_t mac[DEVICE_ID_MAC_LEN] = {0};
    char device_id[DEVICE_ID_BUF_SIZE];
    const bool id_ok = esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK &&
                       device_id_from_mac(mac, device_id, sizeof(device_id));

    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();

    ESP_LOGI(TAG, "boot device_id=%s fw=%s idf=%s reset=%s partition=%s",
             id_ok ? device_id : "unknown", app->version, app->idf_ver,
             reset_reason_str(esp_reset_reason()), running != NULL ? running->label : "unknown");

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_bytes = 0;
    if (esp_flash_get_size(NULL, &flash_bytes) != ESP_OK) {
        flash_bytes = 0;
    }
    ESP_LOGI(TAG, "chip %s rev v%d.%d, %d core(s),%s%s%s flash %" PRIu32 " MB", CONFIG_IDF_TARGET,
             chip.revision / 100, chip.revision % 100, chip.cores,
             (chip.features & CHIP_FEATURE_WIFI_BGN) ? " wifi" : "",
             (chip.features & CHIP_FEATURE_BLE) ? " ble" : "",
             (chip.features & CHIP_FEATURE_EMB_FLASH) ? " emb_flash" : "",
             flash_bytes / (1024U * 1024U));

    ESP_LOGI(TAG, "heap free=%" PRIu32 " min_free=%" PRIu32, esp_get_free_heap_size(),
             esp_get_minimum_free_heap_size());
}

void app_main(void)
{
    log_boot_banner();

    const esp_err_t radar_err = radar_start();
    if (radar_err != ESP_OK) {
        /* Sin radar el nodo sigue arrancando: más adelante igual informa su estado por la red. */
        ESP_LOGE(TAG, "radar_start_failed err=%s", esp_err_to_name(radar_err));
    }

    const TickType_t period = pdMS_TO_TICKS(CONFIG_RADAR_NODE_HEARTBEAT_PERIOD_S * 1000);
    uint32_t prev_reports = 0;
    for (;;) {
        vTaskDelay(period);
        const int64_t uptime_s = esp_timer_get_time() / 1000000;
        radar_stats_t radar;
        radar_get_stats(&radar);
        radar_sample_t sample;
        const int count = radar_latest(&sample) ? sample.report.count : -1;
        /* Tramas por segundo con un decimal: el LD2450 debería mandar unas 10. */
        const uint32_t rate_x10 = (radar.parser.reports - prev_reports) * 10U / CONFIG_RADAR_NODE_HEARTBEAT_PERIOD_S;
        prev_reports = radar.parser.reports;
        ESP_LOGI(TAG,
                 "alive uptime_s=%" PRId64 " heap_free=%" PRIu32 " heap_min_free=%" PRIu32 " radar_count=%d"
                 " radar_rate_hz=%" PRIu32 ".%" PRIu32 " radar_reports=%" PRIu32 " radar_bad=%" PRIu32
                 " radar_skipped=%" PRIu32 " radar_silences=%" PRIu32,
                 uptime_s, esp_get_free_heap_size(), esp_get_minimum_free_heap_size(), count, rate_x10 / 10,
                 rate_x10 % 10, radar.parser.reports, radar.parser.bad_frames, radar.parser.skipped_bytes,
                 radar.silences);
    }
}
