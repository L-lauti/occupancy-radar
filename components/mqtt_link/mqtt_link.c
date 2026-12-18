#include "mqtt_link.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "backoff.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_types.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "mqtt_msg.h"
#include "net.h"

/*
 * Lo que puede acumularse en la cola de esp-mqtt sin conexión. Los eventos no pasan por acá: los guarda la
 * cola persistente de la app (event_queue) y se publican de a pocos, solo con conexión.
 */
#define OUTBOX_LIMIT_BYTES (16 * 1024)
#define KEEPALIVE_S 30

static const char *TAG = "mqtt";

static esp_mqtt_client_handle_t s_client;
static char s_device_id[48];
static char s_cmd_topic[MQTT_MSG_TOPIC_MAX];
static char s_status_topic[MQTT_MSG_TOPIC_MAX];
static char *s_online_payload;
static char *s_will_payload;
static mqtt_link_cmd_cb_t s_on_cmd;
static mqtt_link_connect_cb_t s_on_connect;
static mqtt_link_published_cb_t s_on_published;
static volatile bool s_connected;
static volatile bool s_stopping;
static uint32_t s_connects;
/* La reconexión automática de esp-mqtt reintenta cada 10 s fijos; acá se reintenta con el mismo backoff
 * que el Wi-Fi, y enseguida cuando vuelve la IP. */
static esp_timer_handle_t s_retry_timer;
static backoff_t s_backoff;

/*
 * Solo se intenta conectar con el broker si hay IP.
 *
 * esp_mqtt_client_start() intenta conectarse en el momento. Si se llama antes de que el Wi-Fi tenga
 * IP, el intento falla con "Host is unreachable", y cada reintento del backoff vuelve a fallar hasta
 * que llega la IP: errores en el log que no dicen nada. Por eso:
 * - el cliente arranca recién con la primera IP (o en mqtt_link_start, si ya la había);
 * - sin IP no se programan reintentos: cuando vuelve la IP, on_got_ip() reconecta en el momento.
 * Así, un error de conexión en el log siempre es un problema real (broker caído, certificado,
 * firewall) y no la carrera normal del arranque.
 */
static atomic_bool s_started;

static void log_error(const esp_mqtt_event_t *event)
{
    const esp_mqtt_error_codes_t *e = event->error_handle;
    if (e == NULL) {
        return;
    }
    if (e->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
        /* Acá aparecen los problemas de TLS: certificado del servidor que no coincide con broker_host,
         * CA equivocada o fecha fuera de validez. */
        ESP_LOGW(TAG, "mqtt_transport_error esp_tls=0x%x tls_stack=0x%x errno=%d", e->esp_tls_last_esp_err,
                 e->esp_tls_stack_err, e->esp_transport_sock_errno);
    } else if (e->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        /* 5 (no autorizado) suele ser un certificado de otro dispositivo o uno dado de baja. */
        ESP_LOGW(TAG, "mqtt_refused code=%d", e->connect_return_code);
    } else {
        ESP_LOGW(TAG, "mqtt_error type=%d", e->error_type);
    }
}

/* Llama a esp_mqtt_client_start() una sola vez, venga del arranque o de la primera IP. */
static void start_once(void)
{
    if (atomic_exchange(&s_started, true)) {
        return;
    }
    const esp_err_t err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mqtt_start_failed err=%s", esp_err_to_name(err));
        atomic_store(&s_started, false); /* se vuelve a intentar con la próxima IP */
    }
}

static void retry_cb(void *arg)
{
    (void)arg;
    if (!s_stopping && net_is_connected()) {
        esp_mqtt_client_reconnect(s_client);
    }
}

static void schedule_retry(void)
{
    if (!net_is_connected()) {
        ESP_LOGI(TAG, "mqtt_wait_ip");
        return;
    }
    const uint32_t delay_ms = backoff_next(&s_backoff, esp_random());
    esp_timer_stop(s_retry_timer); /* por si ya había uno programado */
    if (esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000) == ESP_OK) {
        ESP_LOGI(TAG, "mqtt_retry in_ms=%" PRIu32 " attempt=%" PRIu32, delay_ms, s_backoff.attempt);
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    if (s_stopping || s_connected) {
        return;
    }
    if (!atomic_load(&s_started)) {
        start_once(); /* primera IP desde el arranque */
        return;
    }
    /* Si la conexión con el broker se cayó por el Wi-Fi, no tiene sentido esperar el resto del backoff. */
    backoff_reset(&s_backoff);
    esp_timer_stop(s_retry_timer);
    esp_mqtt_client_reconnect(s_client);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t event = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        s_connects++;
        backoff_reset(&s_backoff);
        esp_timer_stop(s_retry_timer);
        ESP_LOGI(TAG, "mqtt_connected connects=%" PRIu32, s_connects);
        esp_mqtt_client_publish(s_client, s_status_topic, s_online_payload, 0, 1, 1);
        esp_mqtt_client_subscribe(s_client, s_cmd_topic, 1);
        if (s_on_connect != NULL) {
            s_on_connect();
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) {
            ESP_LOGW(TAG, "mqtt_disconnected");
        }
        s_connected = false;
        if (!s_stopping) {
            schedule_retry();
        }
        break;
    case MQTT_EVENT_DATA:
        if (event->topic_len != (int)strlen(s_cmd_topic) ||
            strncmp(event->topic, s_cmd_topic, (size_t)event->topic_len) != 0) {
            break;
        }
        if (event->current_data_offset != 0 || event->data_len != event->total_data_len) {
            /* Un comando entra de sobra en el buffer de esp-mqtt; si llega partido, algo anda mal. */
            ESP_LOGW(TAG, "cmd_too_long len=%d", event->total_data_len);
            break;
        }
        if (s_on_cmd != NULL) {
            s_on_cmd(event->data, (size_t)event->data_len);
        }
        break;
    case MQTT_EVENT_PUBLISHED:
        if (s_on_published != NULL) {
            s_on_published(event->msg_id);
        }
        break;
    case MQTT_EVENT_ERROR:
        log_error(event);
        break;
    default:
        break;
    }
}

esp_err_t mqtt_link_start(const mqtt_link_config_t *config)
{
    ESP_RETURN_ON_FALSE(config != NULL && config->host != NULL && config->ca_pem != NULL &&
                            config->cert_pem != NULL && config->key_pem != NULL && config->device_id != NULL &&
                            config->online_payload != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "config");
    ESP_RETURN_ON_FALSE(s_client == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    ESP_RETURN_ON_FALSE(strlen(config->device_id) < sizeof(s_device_id), ESP_ERR_INVALID_ARG, TAG, "device_id");
    ESP_RETURN_ON_FALSE(mqtt_msg_topic(s_cmd_topic, sizeof(s_cmd_topic), config->device_id, "cmd") &&
                            mqtt_msg_topic(s_status_topic, sizeof(s_status_topic), config->device_id, "status"),
                        ESP_ERR_INVALID_ARG, TAG, "topics");
    strcpy(s_device_id, config->device_id);

    s_online_payload = strdup(config->online_payload);
    s_will_payload = mqtt_msg_status_offline("conn_lost");
    ESP_RETURN_ON_FALSE(s_online_payload != NULL && s_will_payload != NULL, ESP_ERR_NO_MEM, TAG, "payloads");
    s_on_cmd = config->on_cmd;
    s_on_connect = config->on_connect;
    s_on_published = config->on_published;

    const esp_mqtt_client_config_t mqtt_cfg = {
        .broker =
            {
                .address = {.hostname = config->host, .port = config->port, .transport = MQTT_TRANSPORT_OVER_SSL},
                /* El nombre que se verifica es broker_host: el certificado del servidor lo trae entre sus
                 * nombres (o IP) alternativos. */
                .verification = {.certificate = config->ca_pem},
            },
        .credentials =
            {
                .client_id = s_device_id,
                .authentication = {.certificate = config->cert_pem, .key = config->key_pem},
            },
        .session =
            {
                .keepalive = KEEPALIVE_S,
                .last_will = {.topic = s_status_topic, .msg = s_will_payload, .qos = 1, .retain = 1},
            },
        .network = {.disable_auto_reconnect = true},
        .outbox = {.limit = OUTBOX_LIMIT_BYTES},
    };
    backoff_init(&s_backoff, CONFIG_NET_BACKOFF_BASE_MS, CONFIG_NET_BACKOFF_MAX_MS);
    const esp_timer_create_args_t timer_args = {.callback = retry_cb, .name = "mqtt_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_retry_timer), TAG, "timer");
    s_client = esp_mqtt_client_init(&mqtt_cfg);
    ESP_RETURN_ON_FALSE(s_client != NULL, ESP_FAIL, TAG, "client init");
    ESP_RETURN_ON_ERROR(esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL), TAG, "ip event");
    /* El handler ya está registrado: si la IP llega justo ahora, start_once() evita arrancar dos veces. */
    const bool has_ip = net_is_connected();
    ESP_LOGI(TAG, "mqtt_start host=%s port=%u client_id=%s wait_ip=%d", config->host, config->port, s_device_id,
             !has_ip);
    if (has_ip) {
        start_once();
    }
    return ESP_OK;
}

bool mqtt_link_is_connected(void)
{
    return s_connected;
}

int mqtt_link_publish(const char *kind, const char *payload, int qos, bool retain)
{
    char topic[MQTT_MSG_TOPIC_MAX];
    if (s_client == NULL || payload == NULL || !mqtt_msg_topic(topic, sizeof(topic), s_device_id, kind)) {
        return -1;
    }
    if (!s_connected) {
        if (qos == 0) {
            return -1;
        }
        /* No bloquea: esp-mqtt lo manda cuando vuelva la conexión. */
        return esp_mqtt_client_enqueue(s_client, topic, payload, 0, qos, retain, true);
    }
    return esp_mqtt_client_publish(s_client, topic, payload, 0, qos, retain);
}

esp_err_t mqtt_link_go_offline(const char *reason, TickType_t timeout)
{
    ESP_RETURN_ON_FALSE(s_client != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    char *payload = mqtt_msg_status_offline(reason);
    ESP_RETURN_ON_FALSE(payload != NULL, ESP_ERR_NO_MEM, TAG, "payload");
    const int msg_id = mqtt_link_publish("status", payload, 1, true);
    mqtt_msg_free(payload);

    /* Esperar a que el broker confirme todo lo pendiente (el ack del comando y este status). */
    const TickType_t start = xTaskGetTickCount();
    while (s_connected && esp_mqtt_client_get_outbox_size(s_client) > 0 && xTaskGetTickCount() - start < timeout) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    const bool flushed = esp_mqtt_client_get_outbox_size(s_client) == 0;
    ESP_LOGI(TAG, "mqtt_offline reason=%s msg_id=%d flushed=%d", reason, msg_id, flushed);
    s_stopping = true;
    esp_timer_stop(s_retry_timer);
    if (atomic_load(&s_started)) { /* sin IP desde el arranque, el cliente nunca arrancó */
        esp_mqtt_client_disconnect(s_client);
        esp_mqtt_client_stop(s_client);
    }
    s_connected = false;
    return msg_id >= 0 && flushed ? ESP_OK : ESP_ERR_TIMEOUT;
}

uint32_t mqtt_link_connects(void)
{
    return s_connects;
}
