#pragma once

/*
 * Conexión MQTT con el servidor: TLS mutuo con el certificado del
 * dispositivo, testamento en `status`, `status` online al conectarse y
 * suscripción a `cmd`. Si se corta, reintenta con backoff exponencial y
 * jitter (el mismo del Wi-Fi), y enseguida cuando el Wi-Fi vuelve a tener IP.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Llega un mensaje de `cmd`. Corre en la tarea de esp-mqtt: no bloquear. */
typedef void (*mqtt_link_cmd_cb_t)(const char *data, size_t len);
/** Se conectó (o reconectó) y ya publicó `status` online. Corre en la tarea de esp-mqtt. */
typedef void (*mqtt_link_connect_cb_t)(void);
/**
 * El broker confirmó (PUBACK) el mensaje QoS 1 @p msg_id, el número que devolvió
 * mqtt_link_publish(). Corre en la tarea de esp-mqtt: no bloquear.
 */
typedef void (*mqtt_link_published_cb_t)(int msg_id);

typedef struct {
    const char *host;
    uint16_t port;
    /* Los PEM tienen que seguir existiendo mientras dure la conexión: esp-mqtt no los copia. */
    const char *ca_pem;
    const char *cert_pem;
    const char *key_pem;
    const char *device_id;      /**< Client id y parte de los topics. */
    const char *online_payload; /**< `status` que se publica en cada conexión. Se copia. */
    mqtt_link_cmd_cb_t on_cmd;
    mqtt_link_connect_cb_t on_connect;
    mqtt_link_published_cb_t on_published;
} mqtt_link_config_t;

esp_err_t mqtt_link_start(const mqtt_link_config_t *config);

bool mqtt_link_is_connected(void);

/**
 * Publica en occ/v1/{id}/{kind}. Sin conexión, los mensajes QoS 0 se
 * descartan y los QoS 1 quedan en la cola de esp-mqtt hasta reconectar.
 * Devuelve el id del mensaje (0 para QoS 0), -1 si no se pudo y -2 si la cola
 * está llena.
 */
int mqtt_link_publish(const char *kind, const char *payload, int qos, bool retain);

/**
 * Antes de un reinicio planificado: publica `status` offline con @p reason,
 * espera hasta @p timeout a que salga todo lo pendiente y cierra la conexión.
 * Al cerrarla de forma ordenada el broker descarta el testamento, por eso hay
 * que avisar antes.
 */
esp_err_t mqtt_link_go_offline(const char *reason, TickType_t timeout);

/** Conexiones al broker desde el arranque. */
uint32_t mqtt_link_connects(void);

#ifdef __cplusplus
}
#endif
