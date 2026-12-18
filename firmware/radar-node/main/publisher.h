#pragma once

/*
 * Tarea publisher: pasa cada reporte del radar por la lógica de ocupación
 * (components/occupancy) y manda sus eventos, la telemetría (2 por segundo),
 * el diagnóstico (cada 30 s) y el log remoto.
 */

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Requiere nvs_flash_init(), radar_start() y mqtt_link_start(). */
esp_err_t publisher_start(void);

/** Eventos que no se pudieron publicar ni encolar desde el arranque (el `dropped` de `diag`). */
uint32_t publisher_dropped(void);

#ifdef __cplusplus
}
#endif
