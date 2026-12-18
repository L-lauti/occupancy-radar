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
    bool counted;  /**< La lógica de ocupación lo cuenta como persona (no es un fantasma ni está excluido). */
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
/** @p count: personas contadas, que pueden ser menos que los objetivos que ve el radar. */
char *mqtt_msg_telemetry(double ts, unsigned count, const mqtt_msg_target_t *targets, size_t n_targets);
char *mqtt_msg_count_changed(double ts, uint32_t seq, unsigned count, unsigned prev);
/** Cambió cuántas personas hay en el área @p zone. */
char *mqtt_msg_zone_changed(double ts, uint32_t seq, const char *zone, unsigned count, unsigned prev);
/** Alguien cruzó la línea de paso: @p inward true si entró. */
char *mqtt_msg_line_crossed(double ts, uint32_t seq, bool inward);
char *mqtt_msg_diag(const mqtt_msg_diag_t *diag);
/** @p level: "debug", "info", "warning" o "error". */
char *mqtt_msg_log(double ts, const char *level, const char *tag, const char *msg);
/** @p progress fuera de 0..100 y @p detail NULL no se mandan. */
char *mqtt_msg_cmd_ack(const char *id, const char *status, int progress, const char *detail);

/*
 * El core dump de la última falla viaja en el topic `coredump`: primero un
 * resumen y después el volcado en partes de hasta MQTT_MSG_COREDUMP_CHUNK_MAX
 * bytes en base64. Así cada mensaje, con el JSON y el topic, entra en el
 * buffer de 1 KB de esp-mqtt. El sha256 del volcado entero identifica a qué
 * volcado pertenece cada parte.
 */
#define MQTT_MSG_COREDUMP_CHUNK_MAX 512
#define MQTT_MSG_COREDUMP_BT_MAX 16
#define MQTT_MSG_COREDUMP_REASON_MAX 128 /**< Se recorta el motivo, con el NUL. */

typedef struct {
    const char *sha256;           /**< 64 dígitos hexadecimales del volcado entero. */
    uint32_t size;                /**< Bytes del volcado. */
    const char *fw;               /**< Versión que falló; NULL si ya no está en la flash. */
    const char *elf_sha256;       /**< Comienzo del sha256 del ELF de la app que falló, en hexadecimal. */
    const char *task;             /**< Tarea que falló. */
    uint32_t pc;                  /**< Dónde falló. */
    const char *reason;           /**< Motivo de la falla; NULL si no se sabe. */
    bool has_addr;
    uint32_t addr;                /**< La dirección que no se pudo leer o escribir (EXCVADDR o mtval). */
    const uint32_t *backtrace;    /**< PC de cada llamada, de la que falló hacia afuera (solo en Xtensa). */
    size_t n_backtrace;           /**< Se mandan como mucho MQTT_MSG_COREDUMP_BT_MAX. */
    bool backtrace_corrupted;
} mqtt_msg_coredump_info_t;

char *mqtt_msg_coredump_info(const mqtt_msg_coredump_info_t *info);
/** La parte del volcado @p sha256 que empieza en @p off. @p len de 1 a MQTT_MSG_COREDUMP_CHUNK_MAX. */
char *mqtt_msg_coredump_chunk(const char *sha256, uint32_t off, const uint8_t *data, size_t len);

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

/* Tamaños de los campos de `args` del comando `ota`, con el NUL. */
#define MQTT_MSG_OTA_VERSION_MAX 32 /**< Como `version` de esp_app_desc_t. */
#define MQTT_MSG_OTA_URL_MAX 256
#define MQTT_MSG_OTA_SHA256_MAX 65 /**< 64 dígitos hexadecimales. */

typedef struct {
    char version[MQTT_MSG_OTA_VERSION_MAX];
    char url[MQTT_MSG_OTA_URL_MAX];
    char sha256[MQTT_MSG_OTA_SHA256_MAX];
    uint32_t size; /**< Bytes de la imagen. */
} mqtt_msg_ota_args_t;

/**
 * Lee `args` de un comando `ota` (el mismo mensaje que mqtt_msg_parse_cmd()).
 * Devuelve false si falta un campo, si tiene otro tipo o no entra, o si
 * `size` no es un entero de 1 a UINT32_MAX. Qué significan los valores lo
 * valida el componente ota.
 */
bool mqtt_msg_parse_ota_args(const char *data, size_t len, mqtt_msg_ota_args_t *out);

#ifdef __cplusplus
}
#endif
