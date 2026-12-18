#include "commands.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#include "led.h"
#include "mqtt_link.h"
#include "mqtt_msg.h"
#include "ota.h"
#include "radar.h"
#include "sdkconfig.h"

#define QUEUE_LEN 4
#define TASK_STACK 6144
#define TASK_PRIORITY 3
#define IDENTIFY_MS 5000
#define RADAR_TIMEOUT pdMS_TO_TICKS(3000)
/* Tiempo para que salgan el ack y el status offline antes de reiniciar. */
#define OFFLINE_TIMEOUT pdMS_TO_TICKS(3000)
#define NVS_NAMESPACE "node"
#define NVS_PENDING_KEY "pend_cmd"

static const char *TAG = "commands";

#if CONFIG_RADAR_NODE_TEST_CRASH
#define TEST_CRASH_NAME , "crash"
#else
#define TEST_CRASH_NAME
#endif

static const char *const NAMES_WITH_LED[] = {"reboot", "identify", "radar_reset", "ota" TEST_CRASH_NAME};
static const char *const NAMES_WITHOUT_LED[] = {"reboot", "radar_reset", "ota" TEST_CRASH_NAME};

/* Lo que pasa por la cola: el comando y, si es `ota`, sus argumentos ya leídos. */
typedef struct {
    mqtt_msg_cmd_t cmd;
    mqtt_msg_ota_args_t ota;
} queued_cmd_t;

static QueueHandle_t s_queue;

static void ack(const char *id, const char *status, const char *detail)
{
    char *json = mqtt_msg_cmd_ack(id, status, -1, detail);
    if (json == NULL) {
        ESP_LOGW(TAG, "ack_failed id=%s", id);
        return;
    }
    mqtt_link_publish("cmd/ack", json, 1, false);
    mqtt_msg_free(json);
}

static bool save_pending(const char *id)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_set_str(nvs, NVS_PENDING_KEY, id) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}

static void do_reboot(const mqtt_msg_cmd_t *cmd)
{
    ack(cmd->id, "accepted", "reiniciando");
    if (!save_pending(cmd->id)) {
        /* Sin el id guardado, después del arranque no se puede confirmar con done: el comando queda en accepted. */
        ESP_LOGW(TAG, "pending_save_failed id=%s", cmd->id);
    }
    ESP_LOGI(TAG, "reboot_requested id=%s", cmd->id);
    mqtt_link_go_offline("reboot", OFFLINE_TIMEOUT);
    esp_restart();
}

#if CONFIG_RADAR_NODE_TEST_CRASH
/* En una variable volatile: escribir en NULL directo el compilador lo puede cambiar por otra instrucción. */
static volatile uint32_t *volatile s_crash_target = NULL;

/* Aparte y sin inline, para que el backtrace del core dump muestre de dónde vino la falla. */
static void __attribute__((noinline)) crash_now(void)
{
    *s_crash_target = 0xDEAD;
}

/*
 * Falla de prueba: deja un core dump como una falla de verdad. No avisa al
 * broker que se va, así que el servidor se entera por el último deseo de la
 * conexión, igual que si se cayera solo.
 */
static void do_crash(const mqtt_msg_cmd_t *cmd)
{
    ack(cmd->id, "accepted", "provocando la falla de prueba");
    if (!save_pending(cmd->id)) {
        ESP_LOGW(TAG, "pending_save_failed id=%s", cmd->id);
    }
    ESP_LOGW(TAG, "crash_requested id=%s", cmd->id);
    vTaskDelay(pdMS_TO_TICKS(500)); /* que salga el ack */
    crash_now();
}
#endif

static void execute(const queued_cmd_t *item)
{
    const mqtt_msg_cmd_t *cmd = &item->cmd;
    ESP_LOGI(TAG, "cmd id=%s cmd=%s", cmd->id, cmd->cmd);
    if (strcmp(cmd->cmd, "ota") == 0) {
        ota_start(cmd->id, &item->ota);
    } else if (ota_busy()) {
        /* Durante la descarga no se reinicia ni se toca el radar: se cortaría la actualización. */
        ack(cmd->id, "failed", "hay una actualización en curso");
    } else if (strcmp(cmd->cmd, "reboot") == 0) {
        do_reboot(cmd);
#if CONFIG_RADAR_NODE_TEST_CRASH
    } else if (strcmp(cmd->cmd, "crash") == 0) {
        do_crash(cmd);
#endif
    } else if (strcmp(cmd->cmd, "identify") == 0) {
        if (led_identify(IDENTIFY_MS)) {
            ack(cmd->id, "done", "LED parpadeando 5 s");
        } else {
            ack(cmd->id, "failed", "este nodo no tiene LED configurado");
        }
    } else if (strcmp(cmd->cmd, "radar_reset") == 0) {
        ack(cmd->id, "in_progress", "reiniciando el radar");
        if (radar_restart(RADAR_TIMEOUT)) {
            ack(cmd->id, "done", "radar reiniciado");
        } else {
            ack(cmd->id, "failed", "el radar no respondió");
        }
    } else {
        char detail[64];
        snprintf(detail, sizeof(detail), "comando desconocido: %s", cmd->cmd);
        ack(cmd->id, "failed", detail);
    }
}

static void commands_task(void *arg)
{
    (void)arg;
    static queued_cmd_t item;
    for (;;) {
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) == pdTRUE) {
            execute(&item);
        }
    }
}

esp_err_t commands_start(void)
{
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(queued_cmd_t));
    if (s_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(commands_task, "commands", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void commands_on_message(const char *data, size_t len)
{
    /* Estático: corre siempre en la tarea de esp-mqtt y así no ocupa su stack. */
    static queued_cmd_t item;
    mqtt_msg_cmd_t *cmd = &item.cmd;
    switch (mqtt_msg_parse_cmd(data, len, cmd)) {
    case MQTT_MSG_CMD_OK:
        break;
    case MQTT_MSG_CMD_BAD_VERSION:
        ack(cmd->id, "failed", "versión de contrato no soportada");
        return;
    case MQTT_MSG_CMD_NO_CMD:
        ack(cmd->id, "failed", "falta el comando");
        return;
    case MQTT_MSG_CMD_NO_ID:
    case MQTT_MSG_CMD_BAD_JSON:
    default:
        /* Sin id no hay a quién contestar. */
        ESP_LOGW(TAG, "cmd_invalid len=%u", (unsigned)len);
        return;
    }
    if (strcmp(cmd->cmd, "ota") == 0) {
        if (!mqtt_msg_parse_ota_args(data, len, &item.ota)) {
            ack(cmd->id, "failed", "faltan datos de la actualización");
            return;
        }
    } else {
        memset(&item.ota, 0, sizeof(item.ota));
    }
    if (s_queue == NULL || xQueueSend(s_queue, &item, 0) != pdTRUE) {
        ack(cmd->id, "failed", "el nodo está ocupado con otros comandos");
    }
}

void commands_on_connect(void)
{
    ota_on_connect();
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    char id[MQTT_MSG_CMD_ID_MAX];
    size_t len = sizeof(id);
    if (nvs_get_str(nvs, NVS_PENDING_KEY, id, &len) == ESP_OK) {
        ack(id, "done", "reinició");
        nvs_erase_key(nvs, NVS_PENDING_KEY);
        nvs_commit(nvs);
    }
    nvs_close(nvs);
}

size_t commands_supported(const char *const **names)
{
    if (led_available()) {
        *names = NAMES_WITH_LED;
        return sizeof(NAMES_WITH_LED) / sizeof(NAMES_WITH_LED[0]);
    }
    *names = NAMES_WITHOUT_LED;
    return sizeof(NAMES_WITHOUT_LED) / sizeof(NAMES_WITHOUT_LED[0]);
}
