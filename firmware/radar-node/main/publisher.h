#pragma once

/*
 * Tarea publisher: pasa cada reporte del radar por la lógica de ocupación
 * (components/occupancy), guarda sus eventos en la cola persistente
 * (components/event_queue, en la partición `eventq`) y los publica cuando hay
 * conexión. También manda la telemetría (2 por segundo), el diagnóstico (cada
 * 30 s) y el log remoto.
 */

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Requiere nvs_flash_init() y rlog_init(). Va antes de mqtt_link_start(). */
esp_err_t publisher_start(void);

/** Para el `on_published` de mqtt_link: el broker confirmó @p msg_id. */
void publisher_on_published(int msg_id);

#ifdef __cplusplus
}
#endif
