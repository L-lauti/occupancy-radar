#pragma once

/*
 * Topics y payloads del contrato MQTT (docs/mqtt-api.md). Lógica pura con
 * cJSON, sin ESP-IDF: tests/host la prueba en la PC.
 *
 * Los armadores devuelven un string JSON reservado con malloc que hay que
 * liberar con mqtt_msg_free(), o NULL si falta memoria o un argumento.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Versión del contrato: va en el topic (`v1`) y en el campo `v` de cada payload. */
#define MQTT_MSG_VERSION 1
#define MQTT_MSG_TOPIC_ROOT "occ/v1"
/** Alcanza para "occ/v1/" + un id de hasta 40 caracteres + "/cmd/ack". */
#define MQTT_MSG_TOPIC_MAX 64

#define MQTT_MSG_CMD_ID_MAX 48
#define MQTT_MSG_CMD_NAME_MAX 24

/**
 * Arma "occ/v1/{device_id}/{kind}". Devuelve false si el id está vacío o tiene
 * caracteres que MQTT reserva ('/', '+', '#'), o si no entra en @p out.
 */
bool mqtt_msg_topic(char *out, size_t out_size, const char *device_id, const char *kind);

typedef struct {
    int16_t x;     /**< mm */
    int16_t y;     /**< mm */
    int16_t speed; /**< cm/s */
    uint16_t res;  /**< mm */
} mqtt_msg_target_t;

typedef struct {
    const char *fw;
    uint32_t uptime_s;
    const char *reset_reason;
    bool has_rssi;
    int rssi;
    uint32_t heap_min;
    bool has_temp;
    float temp_c; /**< Se redondea a un decimal. */
    uint32_t queue_len;
    uint32_t dropped;
} mqtt_msg_diag_t;

/*
 * En todos los armadores con @p ts: es la hora Unix en segundos. Si es 0 o
 * negativa (el reloj todavía no se puso en hora) el campo `ts` no se manda y
 * el servidor usa su propia hora de recepción.
 */

char *mqtt_msg_status_online(const char *type, const char *fw, const char *hw, const char *sensor,
                             const char *const *cmds, size_t n_cmds);
char *mqtt_msg_status_offline(const char *reason);
char *mqtt_msg_telemetry(double ts, const mqtt_msg_target_t *targets, size_t n_targets);
char *mqtt_msg_count_changed(double ts, uint32_t seq, unsigned count, unsigned prev);
char *mqtt_msg_diag(const mqtt_msg_diag_t *diag);
/** @p level: "debug", "info", "warning" o "error". */
char *mqtt_msg_log(double ts, const char *level, const char *tag, const char *msg);
/** @p progress fuera de 0..100 y @p detail NULL no se mandan. */
char *mqtt_msg_cmd_ack(const char *id, const char *status, int progress, const char *detail);

void mqtt_msg_free(char *json);

typedef struct {
    char id[MQTT_MSG_CMD_ID_MAX];
    char cmd[MQTT_MSG_CMD_NAME_MAX];
} mqtt_msg_cmd_t;

typedef enum {
    MQTT_MSG_CMD_OK,
    MQTT_MSG_CMD_BAD_JSON,    /**< No es un objeto JSON: no hay a quién responder. */
    MQTT_MSG_CMD_NO_ID,       /**< Falta `id` o es demasiado largo: no hay a quién responder. */
    MQTT_MSG_CMD_BAD_VERSION, /**< `v` distinto de MQTT_MSG_VERSION. `id` queda cargado. */
    MQTT_MSG_CMD_NO_CMD,      /**< Falta `cmd` o es demasiado largo. `id` queda cargado. */
} mqtt_msg_cmd_result_t;

/**
 * Lee un mensaje de `cmd`. @p data no necesita terminar en NUL. Si el
 * resultado es MQTT_MSG_CMD_BAD_VERSION o MQTT_MSG_CMD_NO_CMD, `out->id` es
 * válido y conviene responder `failed`.
 */
mqtt_msg_cmd_result_t mqtt_msg_parse_cmd(const char *data, size_t len, mqtt_msg_cmd_t *out);

#ifdef __cplusplus
}
#endif
