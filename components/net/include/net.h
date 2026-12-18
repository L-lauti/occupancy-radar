#pragma once

/*
 * Wi-Fi en modo estación con reconexión automática. Después de cada
 * desconexión espera según backoff.h antes de reintentar.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Arranca el Wi-Fi y la primera conexión. Requiere nvs_flash_init() y el loop
 * de eventos por defecto. @p hostname es el nombre que ve el router (el id del
 * dispositivo). Los strings se copian.
 */
esp_err_t net_start(const char *ssid, const char *password, const char *hostname);

/** true si hay conexión con IP. */
bool net_is_connected(void);

/** Espera hasta tener IP o hasta @p timeout. Devuelve net_is_connected(). */
bool net_wait_connected(TickType_t timeout);

/** Señal del AP en dBm. Devuelve false si no hay conexión. */
bool net_rssi(int8_t *out);

/** Desconexiones desde el arranque. */
uint32_t net_disconnects(void);

#ifdef __cplusplus
}
#endif
