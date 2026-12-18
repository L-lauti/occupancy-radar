#pragma once

/*
 * Actualización de firmware por HTTPS (docs/mqtt-api.md, "Actualización de
 * firmware (OTA)").
 *
 * ota_start() descarga la imagen en una tarea propia y la escribe en el slot
 * que no se está usando. Antes de borrar el slot mira el encabezado (chip,
 * proyecto y versión); al terminar comprueba el tamaño, el sha256 y la firma
 * (CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT), guarda el comando en la
 * NVS y reinicia en el slot nuevo.
 *
 * Al arrancar, ota_boot() mira si la versión está a prueba. Si lo está, el
 * autotest la marca como válida o vuelve a la anterior
 * (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). Si la versión nueva se cuelga o
 * reinicia antes de confirmarse, el bootloader vuelve solo a la anterior.
 * Las respuestas salen por `cmd/ack`.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "mqtt_msg.h"
#include "ota_check.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Devuelve los chequeos del autotest que pasan en este momento (OTA_CHECK_WIFI | ...). */
typedef uint32_t (*ota_selftest_fn_t)(void);

/**
 * Llamar una vez al arrancar, después de nvs_flash_init(). Lee el comando
 * pendiente y el estado del slot. Si la versión está a prueba, arranca el
 * autotest: consulta @p checks cada segundo y, si en @p timeout_s no pasaron
 * todos los chequeos alguna vez, vuelve a la versión anterior.
 */
esp_err_t ota_boot(ota_selftest_fn_t checks, uint32_t timeout_s);

/** CA con la que se verifica el servidor de firmware. El string tiene que seguir existiendo. */
void ota_set_ca(const char *ca_pem);

/** Manda la respuesta que quedó pendiente del arranque, si hay. Llamar al conectarse al broker. */
void ota_on_connect(void);

/**
 * Arranca una actualización. No bloquea: valida el pedido, responde
 * `accepted` (o `failed`) y descarga en su propia tarea, que sigue
 * informando por `cmd/ack`.
 */
void ota_start(const char *cmd_id, const mqtt_msg_ota_args_t *args);

/** Hay una descarga en curso. */
bool ota_busy(void);

#ifdef __cplusplus
}
#endif
