/*
 * radar-node, fase 2.
 *
 * Arranca, escribe en el log un banner de identidad y empieza a leer el
 * LD2450 por la UART1. Si el nodo está aprovisionado (partición certs, ver
 * tools/provision), se conecta al Wi-Fi y al broker MQTT con mTLS, publica
 * telemetría, eventos, diagnóstico y log, y atiende comandos, la OTA
 * incluida. Sin aprovisionar, solo escribe el latido por la consola.
 *
 * Si arranca una versión nueva que todavía está a prueba, el autotest de la
 * OTA espera Wi-Fi, broker y tramas del radar; si no llegan a tiempo, vuelve
 * a la versión anterior.
 *
 * Las líneas del log usan pares clave=valor (en inglés) para que las
 * herramientas puedan parsearlas.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "commands.h"
#include "devcfg_creds.h"
#include "device_id.h"
#include "led.h"
#include "mqtt_link.h"
#include "mqtt_msg.h"
#include "net.h"
#include "ota.h"
#include "publisher.h"
#include "radar.h"
#include "remote_log.h"
#include "sysinfo.h"
#include "wallclock.h"

static const char *TAG = "radar-node";

/* El id que sale de la MAC; se llena en log_boot_banner(). */
static char s_mac_id[DEVICE_ID_BUF_SIZE];

static void log_boot_banner(void)
{
    /* La MAC de la estación Wi-Fi es la que muestra el router: así el id se
     * encuentra fácil en la lista de clientes DHCP. */
    uint8_t mac[DEVICE_ID_MAC_LEN] = {0};
    const bool id_ok = esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK &&
                       device_id_from_mac(mac, s_mac_id, sizeof(s_mac_id));
    if (!id_ok) {
        s_mac_id[0] = '\0';
    }

    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();

    ESP_LOGI(TAG, "boot device_id=%s fw=%s idf=%s reset=%s partition=%s",
             id_ok ? s_mac_id : "unknown", app->version, app->idf_ver, sysinfo_reset_reason(), running != NULL ? running->label : "unknown");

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

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Solo se pierde el estado del nodo (seq, comando pendiente); las credenciales están en otra partición. */
        ESP_LOGW(TAG, "nvs_erase err=%s", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

/*
 * El LD2450 viene con el Bluetooth prendido y cualquiera cerca puede
 * cambiarle la configuración desde la app del fabricante. Se apaga una vez
 * por aprovisionamiento: en la NVS queda el prov_id con el que ya se apagó.
 * Devuelve el texto para el log de arranque.
 */
static const char *radar_bluetooth_off_once(const char *prov_id)
{
    const char *key = prov_id[0] != '\0' ? prov_id : "sin-id";
    nvs_handle_t nvs;
    if (nvs_open("node", NVS_READWRITE, &nvs) != ESP_OK) {
        return "sin verificar";
    }
    char done_for[sizeof(((devcfg_creds_t *)0)->prov_id)] = "";
    size_t len = sizeof(done_for);
    const char *result;
    if (nvs_get_str(nvs, "bt_off_for", done_for, &len) == ESP_OK && strcmp(done_for, key) == 0) {
        result = "apagado";
    } else if (radar_set_bluetooth(false, pdMS_TO_TICKS(3000))) {
        nvs_set_str(nvs, "bt_off_for", key);
        nvs_commit(nvs);
        result = "apagado ahora";
    } else {
        /* Se reintenta en el próximo arranque. */
        result = "sin respuesta del radar";
    }
    nvs_close(nvs);
    return result;
}

/*
 * Arranca la red y todo lo que va por MQTT. Devuelve false si el nodo no
 * está aprovisionado o algo no arrancó; el latido sigue igual.
 */
static bool start_network(void)
{
    /* Las credenciales quedan en memoria mientras el nodo esté prendido: esp-mqtt no copia los PEM. */
    static devcfg_creds_t creds;
    const esp_err_t err = devcfg_creds_load(&creds);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sin_credenciales err=%s: aprovisionar con tools/provision", esp_err_to_name(err));
        return false;
    }
    if (s_mac_id[0] != '\0' && strcmp(s_mac_id, creds.device_id) != 0) {
        /* tools/provision lo verifica antes de grabar; si pasa igual, manda lo aprovisionado (el
         * certificado es de ese id). */
        ESP_LOGW(TAG, "device_id_mismatch mac_id=%s provisioned=%s", s_mac_id, creds.device_id);
    }

    ota_set_ca(creds.ca_pem);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wallclock_start();
    if (net_start(creds.wifi_ssid, creds.wifi_pass, creds.device_id) != ESP_OK) {
        return false;
    }

    rlog_init();
    if (commands_start() != ESP_OK || publisher_start() != ESP_OK) {
        ESP_LOGE(TAG, "tasks_start_failed");
        return false;
    }

    const char *const *cmds;
    const size_t n_cmds = commands_supported(&cmds);
    char *online =
        mqtt_msg_status_online(sysinfo_project(), sysinfo_fw_version(), CONFIG_IDF_TARGET, "LD2450", cmds, n_cmds);
    const mqtt_link_config_t mqtt = {
        .host = creds.broker_host,
        .port = creds.broker_port,
        .ca_pem = creds.ca_pem,
        .cert_pem = creds.cert_pem,
        .key_pem = creds.key_pem,
        .device_id = creds.device_id,
        .online_payload = online,
        .on_cmd = commands_on_message,
        .on_connect = commands_on_connect,
        .on_published = publisher_on_published,
    };
    const esp_err_t mqtt_err = online != NULL ? mqtt_link_start(&mqtt) : ESP_ERR_NO_MEM;
    mqtt_msg_free(online);
    if (mqtt_err != ESP_OK) {
        ESP_LOGE(TAG, "mqtt_start_failed err=%s", esp_err_to_name(mqtt_err));
        return false;
    }

    /* Queda en la cola del log remoto y sale apenas conecta. */
    const char *bluetooth = radar_bluetooth_off_once(creds.prov_id);
    rlog(RLOG_INFO, TAG, "arranque: firmware %s, motivo %s, bluetooth del radar %s", sysinfo_fw_version(),
         sysinfo_reset_reason(), bluetooth);
    return true;
}

/* Chequeos del autotest de una versión nueva (ver ota_boot()). */
static uint32_t selftest_checks(void)
{
    uint32_t passed = 0;
    if (net_is_connected()) {
        passed |= OTA_CHECK_WIFI;
    }
    if (mqtt_link_is_connected()) {
        passed |= OTA_CHECK_BROKER;
    }
    /* En una variable: con el valor 0 la comparación directa sería siempre cierta y -Wtype-limits avisa. */
    static const uint32_t radar_frames = CONFIG_RADAR_NODE_OTA_SELFTEST_RADAR_FRAMES;
    radar_stats_t radar;
    radar_get_stats(&radar);
    if (radar.parser.reports >= radar_frames) {
        passed |= OTA_CHECK_RADAR;
    }
    return passed;
}

void app_main(void)
{
    log_boot_banner();
    init_nvs();
    led_init();

    const esp_err_t radar_err = radar_start();
    if (radar_err != ESP_OK) {
        /* Sin radar el nodo sigue arrancando: igual informa su estado por la red. */
        ESP_LOGE(TAG, "radar_start_failed err=%s", esp_err_to_name(radar_err));
    }
    const esp_err_t ota_err = ota_boot(selftest_checks, CONFIG_RADAR_NODE_OTA_SELFTEST_TIMEOUT_S);
    if (ota_err != ESP_OK) {
        ESP_LOGE(TAG, "ota_boot_failed err=%s", esp_err_to_name(ota_err));
    }
    const bool online = start_network();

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
                 " radar_skipped=%" PRIu32 " radar_silences=%" PRIu32 " wifi=%d mqtt=%d",
                 uptime_s, esp_get_free_heap_size(), esp_get_minimum_free_heap_size(), count, rate_x10 / 10,
                 rate_x10 % 10, radar.parser.reports, radar.parser.bad_frames, radar.parser.skipped_bytes,
                 radar.silences, online && net_is_connected(), online && mqtt_link_is_connected());
    }
}
