/*
 * radar-node, fase 0.
 *
 * Arranca, escribe en el log un banner de identidad y después un latido
 * periódico por la consola USB-Serial-JTAG. Las fases siguientes agregan el
 * driver del LD2450, la lógica de ocupación, la red, el aprovisionamiento y
 * la OTA.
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

    const TickType_t period = pdMS_TO_TICKS(CONFIG_RADAR_NODE_HEARTBEAT_PERIOD_S * 1000);
    for (;;) {
        vTaskDelay(period);
        const int64_t uptime_s = esp_timer_get_time() / 1000000;
        ESP_LOGI(TAG, "alive uptime_s=%" PRId64 " heap_free=%" PRIu32 " heap_min_free=%" PRIu32,
                 uptime_s, esp_get_free_heap_size(), esp_get_minimum_free_heap_size());
    }
}
