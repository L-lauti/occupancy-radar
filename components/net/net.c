#include "net.h"

#include <inttypes.h>
#include <string.h>

#include "backoff.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "sdkconfig.h"

#define CONNECTED_BIT BIT0

static const char *TAG = "net";

static EventGroupHandle_t s_events;
static esp_timer_handle_t s_retry_timer;
static backoff_t s_backoff;
static esp_netif_t *s_netif;
static uint32_t s_disconnects;
static int64_t s_down_since_us;

static void schedule_retry(void)
{
    const uint32_t delay_ms = backoff_next(&s_backoff, esp_random());
    ESP_LOGI(TAG, "wifi_retry in_ms=%" PRIu32, delay_ms);
    esp_timer_stop(s_retry_timer); /* por si ya había uno programado */
    ESP_ERROR_CHECK(esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000));
}

static void retry_cb(void *arg)
{
    (void)arg;
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi_connect_failed err=%s", esp_err_to_name(err));
        schedule_retry();
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        s_down_since_us = esp_timer_get_time();
        retry_cb(NULL);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = data;
        const EventBits_t bits = xEventGroupClearBits(s_events, CONNECTED_BIT);
        if (bits & CONNECTED_BIT) {
            s_disconnects++;
            s_down_since_us = esp_timer_get_time();
        }
        /* Los códigos de motivo están en esp_wifi_types.h: 15 o 204 suelen ser la clave equivocada,
         * 201 que no encontró la red. */
        ESP_LOGW(TAG, "wifi_disconnected reason=%u rssi=%d", ev->reason, ev->rssi);
        schedule_retry();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        backoff_reset(&s_backoff);
        wifi_ap_record_t ap;
        const int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        ESP_LOGI(TAG, "wifi_connected ip=" IPSTR " rssi=%d down_ms=%" PRId64, IP2STR(&ev->ip_info.ip), rssi,
                 (esp_timer_get_time() - s_down_since_us) / 1000);
        xEventGroupSetBits(s_events, CONNECTED_BIT);
    }
}

esp_err_t net_start(const char *ssid, const char *password, const char *hostname)
{
    ESP_RETURN_ON_FALSE(ssid != NULL && password != NULL && hostname != NULL, ESP_ERR_INVALID_ARG, TAG, "args");
    const size_t ssid_len = strlen(ssid);
    const size_t pass_len = strlen(password);
    wifi_config_t wc = {0};
    ESP_RETURN_ON_FALSE(ssid_len > 0 && ssid_len <= sizeof(wc.sta.ssid), ESP_ERR_INVALID_ARG, TAG, "ssid_len=%u",
                        (unsigned)ssid_len);
    /* WPA2: de 8 a 63 caracteres, o 64 dígitos hexadecimales. Vacía es una red abierta. */
    ESP_RETURN_ON_FALSE(pass_len == 0 || (pass_len >= 8 && pass_len <= sizeof(wc.sta.password)),
                        ESP_ERR_INVALID_ARG, TAG, "pass_len=%u", (unsigned)pass_len);
    ESP_RETURN_ON_FALSE(s_events == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    s_events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_events != NULL, ESP_ERR_NO_MEM, TAG, "event group");
    backoff_init(&s_backoff, CONFIG_NET_BACKOFF_BASE_MS, CONFIG_NET_BACKOFF_MAX_MS);
    const esp_timer_create_args_t timer_args = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_retry_timer), TAG, "timer");

    s_netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(s_netif != NULL, ESP_FAIL, TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(s_netif, hostname), TAG, "hostname");

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "esp_wifi_init");
    /* La clave ya está en la partición certs: que el driver no guarde otra copia en la NVS. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "wifi ev");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "ip ev");

    memcpy(wc.sta.ssid, ssid, ssid_len);
    memcpy(wc.sta.password, password, pass_len);
    wc.sta.threshold.authmode = pass_len > 0 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    /* Con varios AP de la misma red, conectarse al de mejor señal y no al primero que aparezca. */
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    /* Solo se puede cambiar después de esp_wifi_start(). La unidad es 0,25 dBm. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_max_tx_power(CONFIG_NET_WIFI_MAX_TX_POWER), TAG, "tx power");
    int8_t tx_power = 0;
    esp_wifi_get_max_tx_power(&tx_power);
    ESP_LOGI(TAG, "wifi_start ssid_len=%u hostname=%s tx_power_qdbm=%d", (unsigned)ssid_len, hostname, tx_power);
    return ESP_OK;
}

bool net_is_connected(void)
{
    return s_events != NULL && (xEventGroupGetBits(s_events) & CONNECTED_BIT) != 0;
}

bool net_wait_connected(TickType_t timeout)
{
    if (s_events == NULL) {
        return false;
    }
    return (xEventGroupWaitBits(s_events, CONNECTED_BIT, pdFALSE, pdTRUE, timeout) & CONNECTED_BIT) != 0;
}

bool net_rssi(int8_t *out)
{
    wifi_ap_record_t ap;
    if (out == NULL || !net_is_connected() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    *out = ap.rssi;
    return true;
}

uint32_t net_disconnects(void)
{
    return s_disconnects;
}
