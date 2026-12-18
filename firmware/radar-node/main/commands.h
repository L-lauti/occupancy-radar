#pragma once

/*
 * Comandos que llegan por `occ/v1/{id}/cmd`. El mensaje se valida en la tarea
 * de esp-mqtt y se ejecuta en una tarea propia, porque algunos comandos
 * bloquean (reiniciar el radar tarda hasta un par de segundos).
 */

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Requiere nvs_flash_init(). */
esp_err_t commands_start(void);

/** Para mqtt_link_config_t.on_cmd. */
void commands_on_message(const char *data, size_t len);

/** Para llamar en cada conexión: responde el reboot o la OTA que quedaron pendientes del reinicio. */
void commands_on_connect(void);

/** Nombres de los comandos que entiende este nodo, para el `cmds` del status. */
size_t commands_supported(const char *const **names);

#ifdef __cplusplus
}
#endif
