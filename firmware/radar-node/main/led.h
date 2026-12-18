#pragma once

/* El LED de la placa, para el comando `identify`. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Configura el pin y deja el LED apagado. No hace nada si CONFIG_RADAR_NODE_LED_GPIO es -1. */
void led_init(void);

/** true si hay un LED configurado. */
bool led_available(void);

/** Hace parpadear el LED durante @p duration_ms sin bloquear. Devuelve false si no hay LED. */
bool led_identify(uint32_t duration_ms);

#ifdef __cplusplus
}
#endif
